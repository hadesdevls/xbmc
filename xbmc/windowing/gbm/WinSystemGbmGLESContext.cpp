/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WinSystemGbmGLESContext.h"

#include "AviUnderscan.h"
#include "DVPeak.h"
#include "DeepRgb.h"
#include "GPUPowerProfile.h"
#include "GPUSensors.h"
#include "HDR10Tunnel.h"
#include "LangInfo.h"
#include "LinkDither.h"
#include "OptionalsReg.h"
#include "OutputCheckVerdict.h"
#include "OutputSaid.h"
#include "ServiceBroker.h"
#include "StereoGap.h"
#include "WholeBuffer.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPowerHandling.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Utils/AEAudioFormat.h"
#include "cores/AudioEngine/Utils/AEChannelInfo.h"
#include "cores/AudioEngine/Utils/GpuClockHold.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "cores/DataCacheCore.h"
#include "cores/IPlayer.h"
#include "cores/RetroPlayer/process/gbm/RPProcessInfoGbm.h"
#include "cores/RetroPlayer/rendering/VideoRenderers/RPRendererDMAOpenGLES.h"
#include "cores/RetroPlayer/rendering/VideoRenderers/RPRendererFBO.h"
#include "cores/RetroPlayer/rendering/VideoRenderers/RPRendererOpenGLES.h"
#include "cores/VideoPlayer/DVDCodecs/DVDFactoryCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecDRMPRIME.h"
#include "cores/VideoPlayer/DVDDemuxers/DoviL1Graph.h"
#include "cores/VideoPlayer/Process/gbm/ProcessInfoGBM.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/RendererDRMPRIME.h"
#include "cores/VideoSettings.h"
#ifdef HAVE_DVBRIDGE
#include "ProfileMapping.h"
#include "cores/VideoPlayer/VideoRenderers/ActiveAreaZoom.h"
#include "cores/VideoPlayer/VideoRenderers/HadesScopesGL.h"
#include "cores/VideoPlayer/VideoRenderers/HadesScopesInput.h"
#include "cores/VideoPlayer/VideoRenderers/HadesScopesService.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/DVViewGeometry.h"
#endif
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/RendererDRMPRIMEGLES.h"
#include "cores/VideoPlayer/VideoRenderers/LinuxRendererGLES.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "dialogs/GUIDialogHadesBadges.h"
#include "dialogs/GUIDialogHadesMiniInfo.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogYesNo.h"
#include "dialogs/HadesPanelActions.h"
#include "drm/DRMAtomic.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindow.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "jobs/JobManager.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/helpers/DialogHelper.h"
#include "network/ProjectorControl.h"
#include "network/ProjectorFeed.h"
#include "rendering/MatrixGL.h"
#include "rendering/OutputFramebuffer.h"
#include "rendering/gles/GuiCompositeClear.h"
#include "rendering/gles/GuiCompositeShaderGLES.h"
#include "rendering/gles/ScreenshotSurfaceGLES.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/HadesPcmSound.h"
#include "settings/HadesProfileCompare.h"
#include "settings/HadesProfilesKodi.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/SoundChanges.h"
#ifdef HAVE_DVBRIDGE
#include "video/dialogs/GUIDialogVideoSettings.h"
#endif

extern "C"
{
#include <libavutil/channel_layout.h>
#include <libavutil/pixfmt.h>
#include <libswresample/swresample.h>
#ifdef HAVE_DVBRIDGE
#include "dvbridge_colorimetry.h"
#include "dvbridge_dvplus.h"
#include "dvbridge_dvplus_gl.h"
#include "dvbridge_hdr10plus.h"
#include "dvbridge_l5area.h"
#include "dvbridge_lut.h"
#include "dvbridge_measure.h"
#include "dvbridge_measured.h"
#include "dvbridge_scene_map.h"
#include "dvbridge_upscale.h"

#include <libavutil/dovi_meta.h>
#endif
}
#include "settings/PictureDefaultsSetting.h"
#include "threads/SingleLock.h"
#include "utils/BufferObjectFactory.h"
#include "utils/CPUInfo.h"
#include "utils/DMAHeapBufferObject.h"
#include "utils/DumbBufferObject.h"
#include "utils/GBMBufferObject.h"
#include "utils/HDR10PlusVsif.h"
#include "utils/HDRUtils.h"
#include "utils/HadesPlayerInfo.h"
#include "utils/LimitedRange.h"
#include "utils/MemUtils.h"
#include "utils/PlaybackRemedy.h"
#include "utils/PlaybackWatch.h"
#include "utils/PlayerInfoPicture.h"
#include "utils/SdrWide.h"
#include "utils/SoundOutputs.h"
#include "utils/SpeakerPlan.h"
#include "utils/StringUtils.h"
#include "utils/SystemInfo.h"
#include "utils/Temperature.h"
#include "utils/TimeUtils.h"
#include "utils/UDMABufferObject.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"
#include "windowing/WindowSystemFactory.h"
#include "windowing/gbm/DVPlusModeStart.h"
#include "windowing/gbm/DVPlusVBlank.h"
#include "windowing/gbm/HdmiVrrOff.h"
#include "windowing/gbm/HotplugRelink.h"
#include "windowing/gbm/drm/DRMDisplayWatch.h"
#include "windowing/gbm/drm/NvidiaDualMode.h"
// (Hades: FallBackToTmdsMode(), SyncLogsToDisk())
#include "CompileInfo.h"
#include "filesystem/SpecialProtocol.h"
#include "settings/DisplaySettings.h"
#include "utils/URIUtils.h"
#include "windowing/gbm/FrlModeChange.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include <dirent.h>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <spawn.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#ifdef HAVE_DVBRIDGE
#include "DVEndOfStream.h"
#include "DVLatency.h"
#include "DVPassTimes.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVOutputMemory.h"
#include "cores/VideoPlayer/FilmChoiceFile.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "cores/VideoPlayer/DVDStreamInfo.h"
#include "filesystem/File.h"
#include "utils/Digest.h"
#include "drm/DVBridgeRefused.h"
#include "guilib/guiinfo/CoreELECLabels.h"
#include "settings/DisplaySettings.h"
#include "rendering/capture/CaptureService.h"
#include "settings/lib/Setting.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "guilib/IDirtyRegionSolver.h"

#include <linux/sync_file.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

#include <gbm.h>

using namespace KODI::WINDOWING::GBM;

using namespace std::chrono_literals;

namespace
{
// The engine also opens an output when no movie has sent it audio. Use the selected
// stream under the player's lock, not the cached index of a previous selection.
struct PlayingSound
{
  AudioStreamInfo track;
  uint64_t ticket{0};
  bool syncToDisplay{false};
  bool missing{false};
  bool ready{false};
  AEAudioFormat sink;
  CDataCacheCore::SAudioPresentation presentation;
  std::string channels;
  int rate{0};
  int bits{0};
  int bitrate{0};
};

// (the kind of a bitstream: defined with the player information, below)
const char* BitstreamName(CAEStreamInfo::DataType type);

PlayingSound ReadPlayingSound(const CApplicationPlayer& player)
{
  auto& cache = CServiceBroker::GetDataCacheCore();
  PlayingSound sound;
  sound.ticket = cache.StartedPlayerAudio(&sound.syncToDisplay);
  player.GetAudioStreamInfo(CURRENT_STREAM, sound.track);
  if (!sound.track.valid)
    return {};

  IAE* ae = CServiceBroker::GetActiveAE();
  if (ae && !ae->IsSuspended())
  {
    sound.missing = ae->HasNoSink();
    if (!sound.missing && sound.ticket)
      sound.ready = ae->GetCurrentSinkFormat(sound.sink) &&
                    sound.sink.m_dataFormat != AE_FMT_INVALID && sound.sink.m_sampleRate &&
                    sound.sink.m_channelLayout.Count();
  }

  // A decoder may have reported its format before the output started. Music can
  // also switch tracks with the same output while the player information is read.
  if (sound.ticket)
  {
    sound.presentation = cache.GetAudioPresentation();
    sound.channels = cache.GetAudioChannels();
    sound.rate = cache.GetAudioSampleRate();
    sound.bits = cache.GetAudioBitsPerSample();
    sound.bitrate = cache.GetAudioLiveBitRate();
    if (sound.ticket != cache.StartedPlayerAudio())
      return {};
  }
  return sound;
}

// Hades: what the user set that changes the sound that plays (settings/SoundChanges.h), in one line.
// A bitstream is the stream as it is only where its passthrough "decoder" (pt-ac3...) carries it: sound
// that Hades encodes again for the receiver was decoded before.
std::string SoundChangedLine(const PlayingSound& sound, const CApplicationPlayer& player)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!sound.ready || !settings)
    return {};
  KODI::SETTINGS::SOUND::Now now;
  const bool bitstream = sound.sink.m_streamInfo.m_type != CAEStreamInfo::STREAM_TYPE_NULL;
  now.decoded =
      !bitstream || (player.HasVideo() &&
                     !CServiceBroker::GetDataCacheCore().GetAudioDecoderName().starts_with("pt-"));
  now.dolbyDigital = sound.track.codecName == "ac3" || sound.track.codecName == "eac3";
  // (of the codecs that Hades decodes, FFmpeg gives a level of the centre only for these two)
  now.trackCentre = now.dolbyDigital;
  for (std::string channel : StringUtils::Split(sound.channels, ","))
  {
    StringUtils::Trim(channel);
    now.channels += channel.empty() ? 0 : 1;
    now.front |= channel == "FL";
    now.centre |= channel == "FC";
    now.lfe |= channel == "LFE";
  }
  now.speakers = static_cast<int>(sound.sink.m_channelLayout.Count());
  now.centreSpeaker = sound.sink.m_channelLayout.HasChannel(AE_CH_FC);
  now.lfeSpeaker = sound.sink.m_channelLayout.HasChannel(AE_CH_LFE);
  if (player.HasVideo())
  {
    const CVideoSettings video = player.GetVideoSettings();
    now.amplification = video.m_VolumeAmplification;
    now.videoCentre = video.m_CenterMixLevel;
    now.delay = video.m_AudioDelay;
  }
  now.compression = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_HADESDRC);
  now.centreLevel = settings->GetNumber(CSettings::SETTING_AUDIOOUTPUT_HADESCENTRELEVEL);
  now.useTrackCentre = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_HADESDOWNMIXLEVELS);
  now.lfeLevel = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_MIXSUBLEVEL);
  now.upmix = settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_STEREOUPMIX);
  now.dialogueSent = CServiceBroker::GetDataCacheCore().GetAudioDialnormSent().has_value();
  const AE::SOUND::PcmSoundOn on = AE::SOUND::PcmSoundNow();
  now.equalizer = on.equalizer;
  now.room = on.room;
  now.tuned = on.speakers;
  return KODI::SETTINGS::SOUND::Line(KODI::SETTINGS::SOUND::Changes(
      now,
      [](uint32_t id, const std::string& value)
      {
        return StringUtils::Format(
            CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id), value);
      }));
}

// Hades: a word of the player information in the language of the interface: Estuary's string, as
// $ADDON[skin.estuary n] takes it for the rows of the page in every skin; English where there is none
std::string EstuaryWord(uint32_t id, const std::string& english)
{
  const std::string& text =
      CServiceBroker::GetResourcesComponent().GetLocalizeStrings().GetAddonString("skin.estuary",
                                                                                  id);
  return text.empty() ? english : text;
}

// GUI white in HDR (videoscreen.hadesguiwhite), in percent of the BT.2408 reference white; 100, the
// output of Kodi, when the setting cannot be read.
int GuiReferenceWhite()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings || !settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESGUIWHITE))
    return 100;
  return std::clamp(settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESGUIWHITE), 25, 300);
}

// Hades: the tone curve that makes the light of the GUI in HDR (videoscreen.hadesguicurve), as the
// composite takes it (CGuiCompositeShaderGLES::CreateLUTs()): 0, BT.1886 (a 2.4 power with its black
// at zero: how a TV shows the same GUI in SDR, and how ITU-R BT.2408 maps SDR into HDR); 1, a 2.2 power
// (a TV or a monitor set to gamma 2.2); 2, the sRGB EOTF of IEC 61966-2-1, Kodi's own, whose straight
// segment makes the darkest greys lighter than any SDR display shows them. BT.1886, the setting's
// default, when the setting cannot be read.
float GuiToneGamma()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings || !settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESGUICURVE))
    return 2.4f;
  switch (settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESGUICURVE))
  {
    case 1:
      return 2.2f;
    case 2:
      return 0.0f;
    default:
      return 2.4f;
  }
}

// Hades: how long the flip of the frame before is waited for on the ordinary path. It comes with
// the next refresh once the GPU has finished that frame, in tens of milliseconds; one that has
// not come by then does not come (FlipStalled()).
constexpr const char* GPU_FLOOR_MARKER = "/run/hades-gpu-clock-floor"; //!< GpuClockHold.h
constexpr std::chrono::milliseconds FLIP_STALL_WAIT{2000};
// (Hades: stalls that are one failure, and when the output is turned off and on again for them:
// CFlipStallRecovery)

#ifdef HAVE_DVBRIDGE
// How long the flip of a commit is waited for: it comes with the next refresh once the GPU has
// finished the frame, and a commit that waits is made in its place when it does not come.
constexpr int DV_FLIP_WAIT_MS = 1000;
// Hades: how long the end of native Dolby Vision output waits for the change of mode that follows
// a video (EndDVBridgeAfterVideo()). Kodi sets it within a second of the end of the video
// (0.8 s in the tests of 2026-10-14).
constexpr auto DV_END_WAIT = std::chrono::milliseconds(2000);
static_assert(CDVStepDown::LEVELS == DVBRIDGE_STEP_LEVELS,
              "the policy of the fidelity step-down knows the levels of the bridge");

// Wait for a fence that the kernel gave as a file (the out-fence of a commit), and close it.
// Returns whether it signalled; signalledNs gets when it did, by the kernel's monotonic clock,
// if the kernel tells.
bool WaitFence(int fd, int timeoutMs, int64_t* signalledNs = nullptr)
{
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  struct pollfd waited = {fd, POLLIN, 0};
  int ready;
  do
  {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                          end - std::chrono::steady_clock::now()).count();
    ready = poll(&waited, 1, static_cast<int>(std::max<long long>(left, 0)));
  } while (ready < 0 && (errno == EINTR || errno == EAGAIN) &&
           std::chrono::steady_clock::now() < end);
  const bool signalled = ready > 0 && (waited.revents & POLLIN) != 0;
  if (signalled && signalledNs)
  {
    struct sync_fence_info fence = {};
    struct sync_file_info info = {};
    info.num_fences = 1;
    info.sync_fence_info = static_cast<__u64>(reinterpret_cast<uintptr_t>(&fence));
    if (ioctl(fd, SYNC_IOC_FILE_INFO, &info) == 0 && info.num_fences == 1)
      *signalledNs = static_cast<int64_t>(fence.timestamp_ns);
  }
  close(fd);
  return signalled;
}

// Hades: now by the steady clock (CLOCK_MONOTONIC on Linux, the kernel's clock of the flips), in ns
int64_t SteadyNowNs()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
#endif
} // namespace

CWinSystemGbmGLESContext::CWinSystemGbmGLESContext()
  : CWinSystemGbmEGLContext(EGL_PLATFORM_GBM_MESA, "EGL_MESA_platform_gbm")
{
}

// (the thread of the GPU's sensors, when there is one, ends after the reading it may be taking)
CWinSystemGbmGLESContext::~CWinSystemGbmGLESContext() = default;

void CWinSystemGbmGLESContext::Register()
{
  CWindowSystemFactory::RegisterWindowSystem(CreateWinSystem, "gbm");
}

std::unique_ptr<CWinSystemBase> CWinSystemGbmGLESContext::CreateWinSystem()
{
  return std::make_unique<CWinSystemGbmGLESContext>();
}

bool CWinSystemGbmGLESContext::InitWindowSystem()
{
  VIDEOPLAYER::CRendererFactory::ClearRenderer();
  CDVDFactoryCodec::ClearHWAccels();
  CLinuxRendererGLES::Register();
  RETRO::CRPProcessInfoGbm::Register();
  RETRO::CRPProcessInfoGbm::RegisterRendererFactory(new RETRO::CRendererFactoryDMAOpenGLES);
  RETRO::CRPProcessInfoGbm::RegisterRendererFactory(new RETRO::CRendererFactoryOpenGLES);
  RETRO::CRPProcessInfoGbm::RegisterRendererFactory(new RETRO::CRendererFactoryFBO);

  // GLES 3.0 required for 10-bit texture format support (GL_RGB10_A2, GL_R16UI, etc.)
  // Fall back to GLES 2.0 for devices that don't support GLES 3.0 (e.g. lima driver)
  if (!CWinSystemGbmEGLContext::InitWindowSystemEGL(EGL_OPENGL_ES3_BIT, EGL_OPENGL_ES_API))
  {
    if (!CWinSystemGbmEGLContext::InitWindowSystemEGL(EGL_OPENGL_ES2_BIT, EGL_OPENGL_ES_API))
    {
      return false;
    }
  }

  bool general, deepColor;
  m_vaapiProxy.reset(GBM::VaapiProxyCreate(m_DRM->GetRenderNodeFileDescriptor()));
  GBM::VaapiProxyConfig(m_vaapiProxy.get(), m_eglContext.GetEGLDisplay());
  GBM::VAAPIRegisterRenderGLES(m_vaapiProxy.get(), general, deepColor);

  if (general)
  {
    GBM::VAAPIRegister(m_vaapiProxy.get(), deepColor);
  }

  CRendererDRMPRIMEGLES::Register();
  CRendererDRMPRIME::Register();
  CDVDVideoCodecDRMPRIME::Register();
  VIDEOPLAYER::CProcessInfoGBM::Register();

  CScreenshotSurfaceGLES::Register();

  CBufferObjectFactory::ClearBufferObjects();
  CDumbBufferObject::Register();
#if defined(HAS_GBM_BO_MAP)
  CGBMBufferObject::Register();
#endif
#if defined(HAVE_LINUX_MEMFD) && defined(HAVE_LINUX_UDMABUF)
  CUDMABufferObject::Register();
#endif
#if defined(HAVE_LINUX_DMA_HEAP)
  CDMAHeapBufferObject::Register();
#endif

  // Hades: amdgpu's power profile while the Dolby Vision bridge draws with the GPU that Kodi draws
  // with (GPUPOWER): what an earlier Kodi left set and did not undo is undone now
  if (struct stat node{};
      m_DRM && fstat(m_DRM->GetFileDescriptor(), &node) == 0 && S_ISCHR(node.st_mode))
  {
    GPUPOWER::CGPUPowerProfile::Config config;
    config.wanted = [] {
      GPUPOWER::Wanted wanted;
      if (const auto component = CServiceBroker::GetSettingsComponent())
      {
        wanted.profile = component->GetAdvancedSettings()->m_videoDVGpuProfile;
        wanted.forceHigh = component->GetAdvancedSettings()->m_videoDVGpuForceHigh;
        const auto settings = component->GetSettings();
        wanted.raise = settings && settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_HADESGPUCLOCK) &&
                       settings->GetBool(CSettings::SETTING_VIDEOPLAYER_HADESGPUCLOCK);
      }
      return wanted;
    };
    config.log = [](bool warning, const std::string& line) {
      CLog::Log(warning ? LOGWARNING : LOGINFO, "{}", line);
    };
    m_gpuPower = std::make_unique<GPUPOWER::CGPUPowerProfile>(std::move(config), node.st_rdev);
    // Hades: (and what an earlier Kodi left held of an NVIDIA card is let go now)
    if (const auto card = AE::GPUHOLD::NvidiaGpuOfNode("", major(node.st_rdev), minor(node.st_rdev)))
    {
      m_gpuClockCard = *card;
      m_gpuClock = std::make_unique<AE::GPUHOLD::CAsyncHold>(
          [](const std::string& pci) -> std::unique_ptr<AE::GPUHOLD::IClocks>
          { return std::make_unique<AE::GPUHOLD::CNvmlClocks>(pci, GPU_FLOOR_MARKER, AE::GPUHOLD::Kind::FLOOR); },
          [](const std::string& said) { CLog::Log(LOGINFO, "GPU clock hold: {}", said); });
      if (AE::GPUHOLD::StaleLockMarked(GPU_FLOOR_MARKER))
        m_gpuClock->Recover(GPU_FLOOR_MARKER);
    }
  }

  return true;
}

bool CWinSystemGbmGLESContext::BeginRender()
{
  // Hades: the frame goes into the buffer of Kodi's own that is free for it, when the frames go
  // into those (COwnScanout; bound already after the last flip, unless another commit came since)
  BindOwnBack();
  return CRenderSystemGLES::BeginRender();
}

bool CWinSystemGbmGLESContext::SetFullScreen(bool fullScreen,
                                             RESOLUTION_INFO& res,
                                             bool blankOtherDisplays)
{
#ifdef HAVE_DVBRIDGE
  // Hades: a hold of the output ends with a change of mode (CModeChangeHold): the end of the HDR
  // signalling of a video that waited for this change goes out with its commit (STOP), and the
  // mode of a video that has not set up its output yet is dropped for this one (START)
  const bool heldEnd = EndModeHoldForModeChange();
  // Hades: native Dolby Vision output that goes on into the mode of the video that takes it
  // next: its next frame of the transport carries the change of mode, in one commit (CDVModeMove)
  if (!heldEnd && DVModeMoves(res))
    return true;
  // Hades: a video whose native Dolby Vision output ended waiting for this change of mode
  // (EndDVBridgeAfterVideo()): the ordinary output comes back in the new mode, in one commit
  // (FlipDVBridgePage()), with every backend. The other subsystems are told first, as the change
  // of mode below does. Where that commit is refused, the restoration after it is made on its own
  // (nvidia-drm: the output off and on again), in the new mode.
  // If no restoration goes through at all, the mode of the video is selected again: Kodi keeps
  // its resolution when the change of it fails.
  // (Hades: also one that native output moved into, and that no frame carried yet: CDVModeMove)
  const drmModeModeInfo* before = nullptr;
  // (Hades: also the output set up with the Dolby Vision signal for a video that has not taken it,
  // CDVStartSignal: the player stopped, and Kodi sets the mode of the GUI)
  // (Hades: also the menus in Dolby Vision, for a mode they cannot go on into or a video that does not
  // go out natively: CDVModeMove::Moves())
  // Hades: ... and where res needs a window of another size, on a connector where every change of
  // mode goes out with the head turned off and on (a dual-mode DisplayPort connector of nvidia-drm,
  // issue #4): the restoration waits for that window, and goes out with its first frame in the
  // commits that turn the head off with the new mode and on again (RestoreDVInNewWindow(), below).
  // Made on its own here, it turned the head off and on in the mode of the video, and the change
  // of mode turned it off and on again (CModeChangeHold::DVRestoreInNewWindow()).
  bool restoreInNewWindow = false;
  if ((m_dvEndDeferred || m_dvMovePending || m_dvStartWaits || m_dvMenus) &&
      DVModeChangeJoins(m_outputHandover, res))
  {
    // Hades: the frame that marks the end of the signal (video/dveos, off by default) goes first,
    // as the last frame of the transport, in the mode on the output: once the mode of res is
    // selected below, it would be checked against that mode, and committed with what the plane
    // takes of res (PresentDVEndOfStream(), DVBRIDGE::EndOfStreamUnfit())
    if (DVEndOfStreamWanted())
    {
      WaitDVBridgeFlip();
      PresentDVEndOfStream();
    }
    OnLostDevice();
    m_displayLostSent = true;
    before = m_DRM->GetSelectedMode();
    restoreInNewWindow = DVRestoreInNewWindow(m_outputHandover, res);
    if (restoreInNewWindow)
    {
      // (the flip of the last transport frame, before the window of its buffers goes)
      WaitDVBridgeFlip();
    }
    else if (m_DRM->SetMode(res))
    {
      // (Hades: the depth of the link for what this mode will carry goes with the restoration:
      // LinkDepth.h)
      m_linkNextContent = LinkContentOfMode(res);
      const bool restored = EndDVBridge(true, true);
      m_linkNextContent.reset();
      if (restored)
        CLog::Log(LOGINFO,
                  "DVBridge: native Dolby Vision output left with the change of mode to "
                  "{}x{} @ {:.3f} Hz, in one commit",
                  res.iScreenWidth, res.iScreenHeight, res.fRefreshRate);
      else
        CLog::Log(LOGWARNING, "DVBridge: leaving native Dolby Vision with the change of mode did "
                              "not go through; the ordinary output is restored on its own, in the "
                              "new mode");
    }
  }
  if (!restoreInNewWindow && !EndDVBridge())
  {
    m_displayLostSent = false;
    if (before)
      m_DRM->ReselectMode(before);
    return false;
  }
  // Hades: the bridge of native output is kept. Its libplacebo and its renderer belong to the GL
  // context, which a change of mode keeps (only the window surface is made anew: DestroyWindow(),
  // CreateNewWindow()); EndDVBridge() has reset it (the transport state, libplacebo's errors and
  // cached frames). Of the window it keeps only the wrapper of the default framebuffer, which
  // BeginDVBridge() looks at again before native output starts (UpdateScanout()). Made anew here,
  // as it used to be, every video that changes the mode set libplacebo up again and linked all
  // of its programs at its first frames.
  EndDVConversion();
  // Hades: in another mode the link may carry another depth and format: asked again
  ResetOutputDepth();
  // Hades: the change of mode for a video that goes out natively goes out now, with the Dolby
  // Vision signal set up for it, before its first picture and before the player's clock starts
  // (CDVStartSignal). Where it cannot, it is held as below, as before.
  // (Hades: neither this nor the hold below takes a change of another window size, nor one whose
  // link starts from scratch: CModeChangeHold::Possible(), StartHolds())
  if (!heldEnd && !restoreInNewWindow && DVStartSignal(res))
  {
    CRenderSystemGLES::ResetRenderSystem(res.iWidth, res.iHeight);
    return true;
  }
  // Hades: the change of mode for a video that opens waits for the output of that video (its HDR
  // signalling, or native Dolby Vision), and goes out with it in one commit (CModeChangeHold,
  // START). The window keeps its size: nothing of it is made again. Not with the end of the HDR
  // signalling of the video before, which waited for this change (heldEnd): that goes out now,
  // before anything of the next video is set up on it (native Dolby Vision keeps, to put them
  // back, the properties that are on the screen when it starts).
  if (!heldEnd && !restoreInNewWindow && HoldsModeForVideo(res) && HoldModeChange(res))
  {
    CRenderSystemGLES::ResetRenderSystem(res.iWidth, res.iHeight);
    return true;
  }
#endif
  // Hades: what is set is res. Only when res is a 3D output whose window cannot be made (the
  // frame of both eyes, in a buffer that the driver takes for it) is it the resolution without
  // that output, until the resolution is set once more (StereoWindowFailed()).
  RESOLUTION_INFO plain;
  RESOLUTION_INFO* output = &res;
  const bool newWindow = res.iWidth != m_nWidth || res.iHeight != m_nHeight;
  if (newWindow)
  {
    CLog::Log(LOGDEBUG, "CWinSystemGbmGLESContext::{} - resolution changed, creating a new window",
              __FUNCTION__);
#ifdef HAVE_DVBRIDGE
    // (Hades: the window of native output goes with it still captured: DestroyWindow() leaves the
    // restoration to the new one, RestoreDVInNewWindow())
    m_dvRestoreInNewWindow = restoreInNewWindow;
#endif
    const bool made = CreateNewWindow("", fullScreen, res);
#ifdef HAVE_DVBRIDGE
    m_dvRestoreInNewWindow = false;
#endif
    if (!made && StereoWindowFailed(res, "its window could not be made", plain))
    {
      output = &plain;
      CreateNewWindow("", fullScreen, plain);
    }
  }
#ifdef HAVE_DVBRIDGE
  // Hades: native Dolby Vision left with the change of mode, after its new window (above)
  if (restoreInNewWindow && !RestoreDVInNewWindow(res))
  {
    CRenderSystemGLES::ResetRenderSystem(res.iWidth, res.iHeight);
    return false;
  }
#endif

  // Hades: the buffer that goes out with the change of mode is one that nothing was drawn into for
  // it: undefined in a new window, and in the window of before an older frame, of the GUI or of a
  // video in the colours of its output. It goes out black, finished before its commit, which has no
  // fence of it. Not where the mode is the one on the output already: the picture goes on there.
  if (newWindow || OtherThanOnOutput(*output))
  {
    CRenderSystemGLES::ResetRenderSystem(output->iWidth, output->iHeight);
    glBindFramebuffer(GL_FRAMEBUFFER, KODI::RENDERING::OutputFramebuffer());
    CRenderSystemGLES::ClearBuffers(KODI::UTILS::COLOR::BLACK);
    glFinish();
  }

  if (!SwapOutputBuffers())
  {
    CEGLUtils::Log(LOGERROR, "eglSwapBuffers failed");
    throw std::runtime_error("eglSwapBuffers failed");
  }

  CWinSystemGbm::SetFullScreen(fullScreen, *output, blankOtherDisplays);
  CRenderSystemGLES::ResetRenderSystem(output->iWidth, output->iHeight);

  return true;
}

#ifdef HAVE_DVBRIDGE
bool CWinSystemGbmGLESContext::RestoreDVInNewWindow(const RESOLUTION_INFO& res)
{
  // The window is the one of res, and its mode is selected (CreateNewWindow()): the restoration
  // goes out with its first frame, black, in that mode, the head turned off with it and on again
  // (FlipDVBridgePage(), withMode; NVIDIA_DUAL_MODE::RestoreRestarts()). The change of mode after
  // it (CWinSystemGbm::SetFullScreen()) finds that mode on the output, and goes out in place.
  // (Hades: the depth of the link for what this mode will carry goes with it: LinkDepth.h)
  m_linkNextContent = LinkContentOfMode(res);
  const bool joined = EndDVBridge(true, true);
  m_linkNextContent.reset();
  if (joined)
  {
    // (in another mode the link may carry another depth and format: asked again, as after the
    // restoration with a mode of the same window)
    ResetOutputDepth();
    CLog::Log(LOGINFO,
              "DVBridge: native Dolby Vision output left with the change of mode to {}x{} @ "
              "{:.3f} Hz, after its new window ({}x{}) was made: the output changes once for both",
              res.iScreenWidth, res.iScreenHeight, res.fRefreshRate, res.iWidth, res.iHeight);
    return true;
  }
  CLog::Log(LOGWARNING, "DVBridge: leaving native Dolby Vision with the change of mode, after its "
                        "new window, did not go through; the ordinary output is restored on its "
                        "own, in the new mode");
  if (EndDVBridge())
  {
    ResetOutputDepth();
    return true;
  }
  // The window is the new one, and nothing of the ordinary output goes out while native output has
  // the output: the restoration is tried again once a second, in this mode (PresentRender())
  m_displayLostSent = false;
  return false;
}
#endif

namespace
{
bool PlayerInfoRequested(KODI::UTILS::PLAYERINFO::CPolledFlag& flag,
                         std::chrono::steady_clock::time_point at)
{
  return flag.Get(at, [at] {
    auto* gui = CServiceBroker::GetGUI();
    CGUIWindow* home = gui ? gui->GetWindowManager().GetWindow(WINDOW_HOME) : nullptr;
    return home && home->PlayerInfoRequested(at);
  });
}

bool PlayerInfoPageVisible(const CGUIWindowManager& windows)
{
  return windows.IsWindowVisible(WINDOW_DIALOG_PLAYER_PROCESS_INFO) ||
         windows.IsWindowVisible(WINDOW_DIALOG_HADES_PLAYER_INFO);
}
} // namespace

#ifdef HAVE_DVBRIDGE
void CWinSystemGbmGLESContext::NoteRefresh()
{
  const auto atomic = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!atomic)
    return;
  if (!m_refreshNoVBlank)
  {
    if (const int64_t ns = DVPlusLastVBlankNs(); ns > 0)
    {
      atomic->RefreshGrid().Refreshed(ns, atomic->RefreshPeriodNs());
      return;
    }
    // (none with this driver, for good; other errors pass, as while the mode changes)
    m_refreshNoVBlank =
        m_dvPlusVBlankSeqError == EOPNOTSUPP && m_dvPlusVBlankLegacyError == EOPNOTSUPP;
  }
  atomic->ReadRefreshFence();
}

std::optional<CRefreshGrid::Refresh> CWinSystemGbmGLESContext::LastRefresh() const
{
  const auto atomic = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  return atomic ? atomic->RefreshGrid().Last(SteadyNowNs()) : std::nullopt;
}
#endif

void CWinSystemGbmGLESContext::PresentRender(bool rendered, bool videoLayer)
{
  if (!m_bRenderCreated)
    return;
#ifdef HAVE_DVBRIDGE
  // Hades (3.0.1): what the video analyser took of this frame is counted once it is on its way to the display, whatever
  // way it went (nothing while it is closed)
  struct CCount
  {
    ~CCount() { HADES_SCOPES::Delivered(); }
  } count;
  // Hades (3.0.1): ... and when the output refreshed last, for the player's clock (RefreshGrid.h)
  struct CRefreshed
  {
    CWinSystemGbmGLESContext& window;
    ~CRefreshed() { window.NoteRefresh(); }
  } refreshed{*this};
#endif
  // Hades: GL_GPU_DISJOINT_EXT is read again by the first reader of GPU times after this (CGpuDisjoint)
  m_gpuDisjoint.Frame();
  // Hades (3.0): the colour that a meter waits for is in this frame (Measure())
  MeasurePresented();
  // Hades: a picture of Kodi's renderer in this pass whose refresh is counted (KodiPictureDrawn()); -1: none
  const int kodiDrawn = std::exchange(m_kodiFlipDrawn, -1);
  // Hades: a frame whose GUI pass was left out (CDVGuiReuse) where the picture and the GUI over it
  // were drawn into the window's buffer (the HDR10/HLG composite: EndGuiComposite()) is a whole
  // frame, swapped as one whose GUI pass drew. Kodi's Render() says rendered of its GUI pass
  // alone: such a frame was never swapped, and the picture stood still while no control was dirty.
  rendered = CDVGuiReuse::Presents(rendered, std::exchange(m_guiBackDrawn, false));

  NotifyLimitedInput();
#ifndef HAVE_DVBRIDGE
  PublishPlayerInfo();
#endif
  // Hades: the system slept since the last frame, and the output has not been looked at for it: set
  // again before this frame is committed, if the kernel left it off (CSleepWatch)
  LookForWake();
  // Hades: the modes of the display, where a hot-plug event of the device came (nothing otherwise)
  LookAtModes();
  // Hades: ... and the picture on its way to another display (SwitchDisplay(); nothing otherwise)
  TickDisplaySwitch();
  // Hades: ... and its link, where the kernel marks it Bad (link-status; nothing otherwise); where
  // the driver refused to set up native output again, the ordinary output now, as for frames whose
  // flips do not come (DVPresentStalled())
  if (LookAtLinkStatus() && m_outputHandover.HoldsOutput())
    EndDVBridge();
  // Hades: ... and a frame for a commit that is due, where this pass draws none (a change of mode
  // that the driver refused, the outputs that Kodi does not use turned off)
  AskFrameForCommit(rendered || videoLayer);
  // Hades: ... and its link, where it came back on a scrambled HDMI link of nvidia-drm
  LookForRelink();
  // Hades: ... or because somebody asked for the signal to be sent again (nothing otherwise)
  LookForLinkAgain();
  // Hades: ... and whether the display locked onto HDR of more than 8 bits that the parameters of
  // nvidia-modeset made (HdrMoreBits.h)
  LookForHdrLock();
  // Hades: ... and onto deep colour above 340 MHz on i915 or xe (DeepColourLock.h)
  LookForDeepLock();
  // Hades: ... and underscanned in the AVI InfoFrame of every picture, as the setting says
  // (AviUnderscan.h)
  LookForAviUnderscan();

#ifdef HAVE_DVBRIDGE
  // Hades: a frame of the menus in HDR10 is presented (the question to keep them waits for it: CDVMenusKeep)
  Hdr10MenusPresented(rendered);
  if (m_sdrMenus && rendered && std::exchange(m_sdrMenusFirst, false))
    m_sdrMenusCheck = true;
  // Hades: the frame that the render manager chose for this pass, if it chose one (CPresentLag)
  m_lagFrameNs = TakeChosenFrame();
  // (Hades: ... and when its sound is played, and when by Kodi's display latency alone)
  m_lagFrameSoundNs = m_lagFrameNs > 0 ? m_lagChosenSoundNs.load() : 0;
  m_lagFrameModelNs = m_lagFrameNs > 0 ? m_lagChosenModelNs.load() : 0;
  // (Hades: what was measured of them, judged now and then: CMeasuredLatency)
  MeasuredJudge(false);
  // Hades: ... and whether it is the first after a seek (VideoSeekShown()): the time of its flip is
  // not taken against the player's clock, which has just started again
  m_passSeekNs = std::exchange(m_seekShownNs, 0);
  if (m_passSeekNs > 0)
    m_lagFrameNs = m_lagFrameSoundNs = m_lagFrameModelNs = 0;
  // Hades: a video has ended and none has begun: what it made for the conversion of its pictures
  // (Dolby Vision sent as HDR10 or HDR10+, HDR10 adapted or mapped to the display: libplacebo's
  // objects and their tables of colour, the measurements of HDR10+, the timers) and the profile of
  // the GPU that it asked for are given back now, not with the next video or the next window. They
  // are made again, where a video needs them, with its first picture.
  if (m_dvConvertRelease.exchange(false) && !m_videoOutputUp && m_dvConvertBridge)
  {
    CLog::Log(LOGINFO,
              "DVBridge: the video has ended: what it made for the conversion of its pictures "
              "and the profile of the GPU are given back");
    EndDVConversion();
  }
  PublishDVInfo(false);
  // Hades: the menus in Dolby Vision (CDVMenus)
  if (m_dvMenus)
  {
    PresentDVMenus(rendered);
    SendDisplayReset();
    return;
  }
  if (m_outputHandover.HoldsOutput() && m_dvRepeat)
  {
    // Hades: the picture on the screen is the one this frame would draw (RenderDVBridge())
    m_dvRepeat = false;
    KeepDVBridgeFrame();
    SendDisplayReset();
    return;
  }
  m_dvRepeat = false;
  if (m_outputHandover.HoldsOutput())
  {
    m_videoLagPendingNs = 0; // (Hades: the ordinary output has no commit whose flip is to come)
    const bool attempted = m_dvFrame && m_dvBridge;
    const auto presentStart = std::chrono::steady_clock::now();
    bool presented = false;
    bool presentedAhead = false; //!< Hades: ... and its commit did not wait for its flip
    bool refused = false; //!< Hades: ... or the driver refused it
    // Hades: the commit of this frame changes nothing but the picture (CDVPresentStall): the
    // output carries the transport already, and Kodi has asked for nothing else since
    bool plainFrame = false;
    bool copied = false; //!< Hades: the check copied the transport of this frame
    //! Hades: the time of the flip of the frame before, a frame ahead, that this frame presented the
    //! way that waits waited for (0: none)
    int64_t drainFlipNs = 0;
    // Hades: with something drawn over the picture, the level 5 block that the display is sent
    // is taken out to it (CDVBridgeGLES::Pack()): beyond which edges is measured where the CPU
    // waits for the GPU anyway (the way that waits, below); a frame ahead it does not, and the
    // edges are those of the box of what is drawn (DVCoverBox()), measured without waiting.
    bool ahead = false;
    bool aheadAsked = false;
    auto cover = CDVBridgeGLES::Cover::NONE;
    if (m_dvFrame && m_dvBridge && m_dvDrawnOver)
    {
      // (not the frame that makes a held change of mode: it waits, see CHeldModeAnnouncement below)
      ahead = DVAheadWanted() &&
              m_modeAnnounce.Pending() != CHeldModeAnnouncement::Step::BEFORE_NEXT;
      aheadAsked = true;
      cover = ahead ? CDVBridgeGLES::Cover::BARS : CDVBridgeGLES::Cover::MEASURE;
      // Hades: a frame ahead takes the edges whose bars the box of what is drawn reaches into: the
      // GUI's from the mask of its texture, read back without waiting, and the PQ subtitles' from
      // where they were drawn; until the mask of this GUI is back, the box measured last, held only
      // until then (DVBRIDGE_DV_COVER_GUESS). It was every edge with bars, held 2 s: a subtitle or the
      // volume inside the picture took the bars into the area (issue #40), and a display that lifts
      // the shadows inside the area lifted the bars. (Low-Latency sends no metadata.)
      if (ahead && !m_dvBridge->LowLatency())
      {
        std::array<int, 4> box{};
        m_dvBridge->SetCoverBox(box.data(), DVCoverBox(box));
        cover = CDVBridgeGLES::Cover::BOX;
      }
    }
    m_dvDrawnOver = false;
    m_dvGuiOver = false;
    m_dvOverlaysOver = false;
    m_dvOverlaysEmpty = false;
    // Hades: (the level of the conversion under the GUI of this frame, once it is packed)
    if (m_dvFrame)
      m_dvGuiDrawn = 0;
    // EGL's window framebuffer has a bottom-left GL origin, while transport
    // metadata is indexed from the top-left of the HDMI raster.
    if (m_dvFrame && m_dvBridge && m_dvBridge->Pack(0, m_nWidth, m_nHeight, true, cover))
    {
      // Hades: the level its pixels drawn over were converted at (CDVGuiLevel): its time and its
      // presentation count for that level
      m_dvGuiDrawn = m_dvBridge->GuiDrawn();
      m_dvStepFrame.drawn = m_dvGuiDrawn;
      // Hades: the line over the video gives way where something over the picture makes it be drawn
      // simpler, and follows the active area of the picture (utils/MiniInfo.h)
      if (CGUIDialogHadesMiniInfo::Shown())
      {
        if (m_dvGuiDrawn > 0 || m_dvStepLevel > m_dvStepBase)
          CGUIDialogHadesMiniInfo::GiveWay();
        else
          MiniInfoArea();
      }
      if (auto& timer = m_dvGpuTimers[m_dvGpuTimerIndex]; timer.begun)
      {
        timer.drawn = m_dvGuiDrawn;
        m_dvGpuTimerFrame = static_cast<int>(m_dvGpuTimerIndex);
      }
      DVGpuTimerMark(false);
      // Hades: the transport of this frame as it goes out (video/dvverify), after the time of its
      // GPU work is taken: compared with the reference of its check, drawn before it, or copied
      // for a refresh that may keep it on the screen and be checked
      if (m_dvVerifyPending)
      {
        copied = m_dvBridge->VerifyKeep();
        if (copied && m_dvBridge->VerifyCompare(m_dvVerifyFrame.number))
          DVVerifyCompared(m_dvVerifyFrame);
        else
          m_dvVerify.Missed();
        m_dvVerifyPending = false;
      }
      else if (m_dvPrepared.clean && m_dvVerify.WantsCopy())
        copied = m_dvBridge->VerifyKeep();
      // The way that waits: for the GPU here, and then for the flip in the commit. A frame
      // ahead (see CDVAhead): the kernel waits for the GPU, by the fence of the frame, and
      // the commit returns at once.
      if (!aheadAsked)
        ahead = DVAheadWanted();
      // Hades: a frame that makes a change of mode that was held is told before its commit
      // (CHeldModeAnnouncement), which flushes the renderer: its GPU work is finished first
      if (m_modeAnnounce.Pending() == CHeldModeAnnouncement::Step::BEFORE_NEXT)
        ahead = false;
      // Hades (3.0.1): the signal that the video analyser reads, copied before it is gone; not of the frame's time
      HADES_SCOPES::Leaves();
      const bool swapped = SwapOutputBuffers();
      // The fence is made after the swap, so that it also stands for what the swap itself has
      // the GPU do with the buffer.
      const bool fenced = ahead && swapped && DVAheadFence();
      if (ahead && !fenced)
        ahead = false;
      // Hades: the way that waits finishes the GPU work of the frame after the swap too, as the
      // fence of a frame ahead stands for it, and as FinishDVBridgeRendering() and the frame of the
      // GUI alone (FlipHeldGui()) do: the commit that follows has no in-fence, and the kernel would
      // wait only for a fence that the driver attaches to the buffer itself, which egl-gbm on
      // NVIDIA may not. (It finished the work before the swap, as the fork had it, and what the
      // swap has the GPU do with the buffer was not waited for.)
      if (!ahead && swapped)
      {
        glFinish();
        // Hades (3.0.1): and while the commit waits for the flip, the GPU counts for the video analyser
        HADES_SCOPES::Delivered();
      }
      // Hades: the refresh with which the commit of the last picture kept on the screen in place
      // of a frame presented a frame ahead would have been flipped (KeepDVBridgeFrame()): waited
      // for here, as that flip would be. (Not the same as the flip of a frame, below: then there
      // was no such picture since.)
      if (m_dvRepeatFlipPending)
      {
        uint32_t reached = 0;
        WaitDVBridgeVBlank(true, m_dvRepeatFlip, reached);
        m_dvRepeatFlipPending = false;
      }
      // The flip of the frame before, when its commit did not wait for it. It is waited for
      // here, with this frame on its way through the GPU: the kernel takes one commit at a
      // time, and the buffer that was on the screen until that flip is free only then. The
      // out-fence is taken for that, or because this commit asks for one of its own, which the
      // kernel writes over it. Where no frame is presented a frame ahead, the one that the
      // ordinary path left stays there for it, as it always did.
      if (fenced || m_dvAheadPending)
      {
        int64_t flippedNs = 0;
        if (const int flipBefore = m_DRM->TakeOutFenceFd();
            flipBefore >= 0 && WaitFence(flipBefore, DV_FLIP_WAIT_MS, &flippedNs))
        {
          if (m_dvAheadPending)
          {
            DVAheadFlipped(flippedNs);
            if (!fenced)
              drainFlipNs = flippedNs;
          }
          m_dvAheadPending = false;
        }
      }
      if (m_dvAheadPending)
      {
        // Not known to have come: this commit waits. (The drivers that use the helpers of the
        // kernel then wait for the commit before it as well; nvidia-drm does so only after it
        // has applied this one.) The fence of this frame goes with it all the same. Told once:
        // while the output refuses the frames after it, nothing new is learnt of that flip.
        ahead = false;
        if (!m_dvAheadLost)
        {
          m_dvAheadLost = true;
          DVAheadFailed("the flip of the frame before it was not reported");
        }
      }
      if (swapped)
      {
        DVFlip flip;
        flip.fenced = fenced;
        flip.ahead = ahead;
        if (m_outputHandover.HeldHdr10Tunnel())
        {
          flip.entryReady = m_outputHandover.TransportOn() || RequeueHdr10TunnelEntry();
          if (flip.entryReady)
          {
            CWinSystemGbm::SetHDR10Plus(m_tunnelPacket);
            // The mandatory HDR signal of the entry takes precedence over a light-only change.
            if (m_tunnelLight && m_outputHandover.TransportOn())
              SetHDRLight(*m_tunnelLight, true);
          }
        }
        const auto atomic = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
        plainFrame = m_outputHandover.TransportOn() && atomic && !atomic->HasPendingRequest();
        // Hades: the frame that sets up the transport is a full modeset with every backend: told
        // as a change of mode (CHeldModeAnnouncement::Modeset()). It is not presented a frame
        // ahead (DVAheadWanted() waits for the transport).
        if (!m_outputHandover.TransportOn())
          m_modeAnnounce.Modeset();
        AnnounceHeldModeChange(true);
        presented = FlipDVBridgePage(m_outputHandover, false, &flip);
        presentedAhead = presented && flip.ahead;
        refused = flip.rejected;
        // Hades: a frame ahead that is the first after a seek: the time between its flip and the
        // one before it is the seek's (DVAheadFlipped())
        if (presentedAhead)
          m_dvAheadFlipSeek = m_passSeekNs > 0;
        // Hades: when its flip came against the player's clock (CPresentLag): a commit that waits
        // returned with it; a frame ahead is told with its flip (DVAheadFlipped())
        // (a frame presented the way that waits comes after the flip of any frame ahead before it
        // was told, or known lost: nothing ahead is left to tell)
        if (presented && !presentedAhead)
          m_dvLagAheadNs = m_dvAvAheadNs = m_dvModelAheadNs = 0;
        // (not a frame whose commit carried more than the picture, a modeset: it says nothing of
        // the frames after it)
        if (presented && m_lagFrameNs > 0)
        {
          if (presentedAhead)
          {
            m_dvLagAheadNs = m_lagFrameNs;
            m_dvAvAheadNs = m_lagFrameSoundNs;
            m_dvModelAheadNs = m_lagFrameModelNs;
          }
          else if (plainFrame)
          {
            const int64_t flippedNs = SteadyNowNs();
            m_dvLag.Add(CPresentLag::Way::WAITING, m_lagFrameNs, flippedNs);
            m_dvAv.Add(CPresentLag::Way::WAITING, m_lagFrameSoundNs, flippedNs,
                       ChosenAvSettings());
            MeasuredAdd(CMeasuredLatency::Way::WAITING, m_lagFrameModelNs, flippedNs);
          }
        }
        if (presented)
        {
          // (Hades: a mode that native output moved into went out with it: CDVModeMove)
          m_dvMovePending = false;
          m_dvHandOver = false;
        }
        HeldModeChangeCommitted(presented, true);
        DVAheadEnd(presented, flip);
        if (presented && !m_dvSignalling)
        {
          // Only an accepted video frame starts the question of a trial. A menu is insufficient.
          if (DV_TRIAL::IsNative(m_dvTrial.load()) && m_dvPrepared.valid &&
              !m_outputHandover.HeldHdr10Tunnel() && !m_dvMenus)
            NoteDVTrial(true, {});
          m_dvSignalling = true;
          if (m_outputHandover.HeldHdr10Tunnel())
            CLog::Log(
                LOGINFO,
                "DVBridge: HDR over the tunnel started: the picture goes out as YCbCr 4:2:2 at 12 "
                "bits in the RGB 8 bpc transport, with the AVI InfoFrame of 4:2:2 and the HDR "
                "metadata of the stream (no Dolby VSIF)");
          else
            CLog::Log(LOGINFO, "DVBridge: native Dolby Vision output started");
          // Hades: its frames are chosen as late as their way of presenting puts them on the
          // screen sooner than the ordinary output does (DVFrameLatencyAdjustmentMs())
          m_dvAheadLatencyMs = static_cast<float>(
              DVFrameLatencyAdjustmentMs(true, m_dvAheadShown, DVRefreshPeriodMs()));
          // Hades: ... where the signal was set up with the change of mode (CDVStartSignal): how
          // long after it, and whether its commit changed nothing but the picture
          if (std::exchange(m_dvStartFirstFrame, false))
            CLog::Log(LOGINFO,
                      "DVBridge: the first frame of the video went out {:.0f} ms after the Dolby "
                      "Vision signal that was set up with the change of mode, in a commit {}",
                      std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - m_dvStartAt)
                          .count(),
                      plainFrame ? "of the picture alone" : "that carried more than the picture");
          // Hades: with the older signalling, what goes out, and what to turn off where the TV
          // does not take it (nothing here can tell)
          if (m_outputHandover.HeldHdmi14b())
            TellHdmi14bStart();
          m_dvStats = {};
          m_dvStats.start = std::chrono::steady_clock::now();
          m_dvLastWindow = {};
          m_dvDiscards.store(0, std::memory_order_relaxed);
          m_dvBaseImportFailures.store(0, std::memory_order_relaxed);
          if (m_dvBridge)
          {
            m_dvBridge->TakeL1Changes();
            m_dvBridge->TakeLayerImportFailures();
          }
        }
      }
    }
    // Hades: (a check whose frame was not packed: nothing to compare)
    if (m_dvVerifyPending)
    {
      m_dvVerifyPending = false;
      m_dvVerify.Missed();
    }
    const bool shownDirect = m_dvBridge && m_dvBridge->Direct();
    if (m_dvBridge)
      m_dvBridge->Presented(presented);
    // Hades: what the next frames can keep on the screen instead of drawing it again
    m_dvShown = presented ? m_dvPrepared : DVPicture{};
    // ... and whether what the screen shows is what the check copied last
    m_dvVerifyShownCopied = presented && copied && m_dvPrepared.clean;
    m_dvVerifyShownDirect = shownDirect;
    m_dvPrepared = {};
    if (!presented)
      m_dvRepeatFlipPending = false;
    m_dvFrame = false;
    if (attempted)
    {
      const auto now = std::chrono::steady_clock::now();
      const double presentMs =
          std::chrono::duration<double, std::milli>(now - presentStart).count();
      m_dvStats.presentSumMs += presentMs;
      m_dvStats.presentMaxMs = std::max(m_dvStats.presentMaxMs, presentMs);
      const double periodMs = DVRefreshPeriodMs();
      // Hades: the first frame presented the way that waits after frames presented a frame ahead
      // also waited for the flip of the one before it (the queue of flips empties): its
      // presentation takes up to two refreshes by that alone, and it counted as late and as a gap of
      // 83 ms at 23.976 Hz at every such change. Whether it came with its refresh is from that flip
      // to its own, and so is the gap between them. (The kernel's time of the flip is of
      // CLOCK_MONOTONIC, steady_clock's on Linux; taken only when it is a moment before now, and not
      // long before.)
      double lateMs = presentMs;
      auto shownBefore = m_dvStats.lastShown;
      if (drainFlipNs > 0)
      {
        const auto flipped = std::chrono::steady_clock::time_point(
            std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                std::chrono::nanoseconds(drainFlipNs)));
        if (flipped <= now && now - flipped < std::chrono::seconds(1))
        {
          lateMs = std::chrono::duration<double, std::milli>(now - flipped).count();
          shownBefore = flipped;
        }
      }
      const bool late = periodMs > 0 && lateMs > 1.5 * periodMs;
      // (Hades: not the first frame after a seek: what came before it is the seek's, CSeekTrace)
      if (late && m_passSeekNs == 0)
        m_dvStats.late++;
      // Hades: a frame that was taken and whose flip did not come; the output ends when they do
      // not reach the display (the ordinary output, restored, is told from here on)
      if (presented && DVPresentStalled(plainFrame, presentMs, presentedAhead))
      {
        SendDisplayReset();
        return;
      }
      // Hades: whether the frame came with its refresh, for the fidelity step-down: presented the
      // way that waits, by how long that took; a frame ahead, by the time of its flip, which is
      // told while the next frame is presented (DVAheadFlipped())
      // Hades: the pace it was presented at, for the time of its GPU work (CDVGuiLevel)
      if (presented)
        DVGpuTimerPaced(DVStepPace());
      if (presented && m_dvAheadShown)
        m_dvStepFlipFrame = m_dvStepFrame;
      else if (presented && periodMs > 0)
        DVStepPresented(m_dvStepFrame, late, DVStepPace());
      // Hades: ... and whether frames presented the way that waits miss their refresh again and
      // again, which calls for frames ahead (CDVAhead::PresentedWaiting()): a frame of the video
      // playing, without GUI elements, whose commit changed nothing but the picture, after another
      // one presented that way (the first one after frames ahead waited for their flips too)
      if (presented && !presentedAhead && plainFrame && drainFlipNs == 0 && periodMs > 0 &&
          m_dvStepFrame.valid && m_dvStepFrame.measured)
        DVAheadWaited(late, periodMs);
      if (presented)
      {
        // Hades: the first frame after a seek: the time since the seek was asked for, not a gap
        // (CSeekTrace)
        if (m_passSeekNs > 0)
        {
          m_dvStats.seeks++;
          m_dvStats.seekMaxMs =
              std::max(m_dvStats.seekMaxMs,
                       static_cast<double>(std::max<int64_t>(SteadyNowNs() - m_passSeekNs, 0)) / 1e6);
        }
        else if (m_dvStats.hasLastShown)
          m_dvStats.gapMaxMs = std::max(
              m_dvStats.gapMaxMs,
              std::chrono::duration<double, std::milli>(now - shownBefore).count());
        m_dvStats.lastShown = now;
        m_dvStats.hasLastShown = true;
        m_dvStats.shown++;
        if (m_dvBridge)
        {
          const auto& detail = m_dvBridge->GetPresentedDetail();
          m_dvStats.fel += detail.fel ? 1 : 0;
          m_dvStats.felWithoutLayer += detail.felWithoutLayer ? 1 : 0;
          m_dvStats.reshaped += detail.composed == DVBRIDGE_COMPOSED_RESHAPING ? 1 : 0;
          m_dvStats.ipt += detail.transport == 0 && detail.ipt ? 1 : 0;
          m_dvStats.ycc +=
              detail.transport == 0 && !detail.ipt && detail.signalColorSpace == 0 ? 1 : 0;
        }
      }
      else
        m_dvStats.notShown++;
      if (m_dvSignalling && now - m_dvStats.start >= std::chrono::seconds(10))
        LogDVStats("last 10 s");
      DVBridgeFrameShown(presented, m_dvFramePts, m_tunnelSerial, refused);
    }
    else
    {
      // The output is still captured but no renderer draws natively any more: its restoration
      // failed (a commit refused while the display was off, for example). Try again once a
      // second, so that the GUI comes back instead of staying behind the last Dolby Vision frame.
      // (Hades: or it was left for a display that lost the link, and the driver refused that:
      // CNativeRelink)
      if (!m_dvRendererNative || m_dvNativeRelink.Leaves())
      {
        const auto now = std::chrono::steady_clock::now();
        // The end of a video whose restoration waits for the change of mode that follows
        // (EndDVBridgeAfterVideo()): nothing is shown meanwhile, and the display keeps the last
        // frame. If no change of mode comes, the ordinary output is restored in the mode of the
        // video, as at the end of any other video.
        if (m_dvEndDeferred)
        {
          if (now >= m_dvEndDeferredUntil)
          {
            CLog::Log(LOGINFO,
                      "DVBridge: no change of mode came within {} ms of the end of the video; "
                      "the ordinary output is restored in its mode",
                      DV_END_WAIT.count());
            if (EndDVBridge())
            {
              SendDisplayReset();
              return;
            }
            m_dvRestoreRetry = now;
          }
        }
        // Hades: the output set up with the Dolby Vision signal for the video that opens
        // (CDVStartSignal): kept while the player plays, until the renderer of the video takes
        // it, CDVStartSignal::WAIT_MS at most; then the ordinary output is restored in that mode
        else if (m_dvStartWaits)
        {
          const auto player =
              CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
          const int64_t nowMs =
              std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch())
                  .count();
          const auto wait = m_dvStart.Waiting(nowMs, player && player->IsPlaying());
          if (wait == CDVStartSignal::Wait::STOPPED || wait == CDVStartSignal::Wait::DEADLINE)
          {
            const double waited =
                std::chrono::duration<double, std::milli>(now - m_dvStartAt).count();
            if (wait == CDVStartSignal::Wait::DEADLINE)
            {
              // Hades: no renderer was configured for the video in that time (one that is takes
              // the signal or refuses it, SetVideoOutput()): the video was still opening, which
              // says nothing of the signal; it is set up again for the next video
              const bool back = m_dvStart.Back();
              m_dvStart.Ended();
              CLog::Log(LOGWARNING,
                        "DVBridge: the video was still opening {:.0f} ms after the Dolby Vision "
                        "signal set up with the change of mode went out ({}); the ordinary "
                        "output is restored in that mode, and the signal is set up again for the "
                        "next video",
                        waited,
                        back ? StringUtils::Format(
                                   "{} ms after the display was back; Kodi waited {} ms for "
                                   "it after the change of the refresh rate",
                                   nowMs - m_dvStart.BackMs(),
                                   m_dvStart.BackMs() - m_dvStart.SentMs())
                             : std::string("the display was never said to be back"));
            }
            else
            {
              m_dvStart.Ended();
              CLog::Log(LOGINFO,
                        "DVBridge: the player stopped {:.0f} ms after the Dolby Vision signal was "
                        "set up for its video, before the video took it; the ordinary output is "
                        "restored",
                        waited);
            }
            if (EndDVBridge())
            {
              SendDisplayReset();
              return;
            }
            m_dvRestoreRetry = now;
          }
          // Hades (3.0.1): nothing is drawn until the video takes the output, and no frame tells when
          // it refreshes: the picture on the screen is committed once more, and its flip tells it,
          // for the player's clock to start in step (RefreshGrid.h)
          else if (!m_dvStartRefreshAsked && !LastRefresh())
          {
            m_dvStartRefreshAsked = true;
            FlipDVBridgeAgain(m_outputHandover);
          }
        }
        // Hades: the output kept, in the mode it moved into, for a video whose renderer is not
        // configured yet (CDVModeMove): if none takes it in time, the ordinary output is restored
        // in that mode, in one commit with it
        else if (m_dvHandOver)
        {
          if (now >= m_dvHandOverUntil)
          {
            CLog::Log(LOGINFO,
                      "DVBridge: no video took native Dolby Vision output within {} ms of the "
                      "change of mode; the ordinary output is restored in that mode",
                      CDVModeMove::WAIT_MS);
            if (EndDVBridge())
            {
              SendDisplayReset();
              return;
            }
            m_dvRestoreRetry = now;
          }
        }
        else if (now - m_dvRestoreRetry >= std::chrono::seconds(1))
        {
          m_dvRestoreRetry = now;
          const unsigned int failures = m_dvRestoreFailures;
          const bool relink = m_dvNativeRelink.Leaves();
          if (EndDVBridge())
          {
            CLog::Log(LOGINFO, "DVBridge: ordinary output restored after {} failed attempts",
                      failures);
            // A renderer configured meanwhile set its output state before this restoration.
            // (Hades: one that draws natively goes on as it is, and enters native output again)
            if (relink && m_dvRendererNative)
              DVRelinkTried(true);
            else
              ++m_dvOutputRestores;
            SendDisplayReset();
            return;
          }
        }
      }
      // Nothing was prepared this pass (before the first frame, after a flush): no buffer swap
      // paces the loop, so wait as the ordinary path does when nothing is rendered.
      DVAheadForgetFlip(); // (the next flip does not follow the last one)
      KODI::TIME::Sleep(10ms);
    }
    // A mode switch while native output is captured (refresh-rate adjustment, GUI resolution)
    // must still tell VideoPlayer and the audio engine that the display is back, or playback
    // stays paused by OnLostDisplay().
    SendDisplayReset();
    return;
  }
  // Hades: a change of the output that waits for the next one (CModeChangeHold): nothing is
  // committed meanwhile, and the display keeps the picture it has. VideoPlayer is told that the
  // display is back all the same: the picture whose output the change waits for comes from it.
  // (Hades: but a frame of the GUI that was drawn while a change of mode waits for the video that
  // opens, which goes out alone in the mode on the screen: FlipHeldGui())
  if (!ModeHoldCommits())
  {
    if (rendered && !videoLayer && m_heldGuiFlips && m_modeHold.GuiGoesOn())
    {
      ClearStereoGap(); // (Hades)
      InterleaveStereoRows(); // (Hades)
      if (!SwapOutputBuffers())
      {
        CEGLUtils::Log(LOGERROR, "eglSwapBuffers failed");
        throw std::runtime_error("eglSwapBuffers failed");
      }
      // The commit of the frame alone has no in-fence (FlipPageAlone()): the kernel would wait
      // only for a fence that the driver attaches to the buffer itself, which egl-gbm on NVIDIA
      // may not. The GPU work of the frame, the swap included, is finished first, as it is for a
      // frame of native Dolby Vision output that waits.
      glFinish();
      if (FlipHeldGui())
      {
        SendDisplayReset();
        return;
      }
    }
    KODI::TIME::Sleep(10ms);
    SendDisplayReset();
    return;
  }
#endif

  if (rendered || videoLayer)
  {
#ifdef HAVE_DVBRIDGE
    // Hades: the commit of this frame makes a change of mode that was held (the deadline of the
    // hold passed, or the output of the video is set up): the other subsystems are told of it now,
    // before it, and that the display is back after it (CHeldModeAnnouncement)
    AnnounceHeldModeChange(false);
#endif
    // Hades: the GPU work of the frame goes to its commit as an in-fence whether the commit waits
    // for its flip or not, with low latency presentation (a game full screen) too: without it the
    // kernel would wait only for a fence that the driver attaches to the buffer itself, which
    // egl-gbm on NVIDIA may not (FlipHeldGui() and the frames of native Dolby Vision output that
    // wait finish their GPU work for that reason). With low latency the waits for the flip of the
    // frame before return at once: it came with its own commit, which waited for it.
    const bool fenced = !videoLayer && m_eglFence;
    // A frame committed without waiting reaches the screen a vblank later
    bool async = fenced && !m_lowLatencyPresentation;
    // (Hades: said once each way)
    if (const bool lowLatency = fenced && m_lowLatencyPresentation; lowLatency != m_lowLatencySaid)
    {
      m_lowLatencySaid = lowLatency;
      CLog::LogF(LOGINFO, "{}",
                 lowLatency ? "low latency presentation (a game is full screen): each frame is "
                              "committed with the fence of its GPU work and waited for until it is "
                              "on the screen"
                            : "low latency presentation has ended: frames are committed without "
                              "waiting for their flip again");
    }
    int lagFd = -1; // (Hades: the out-fence of the frame before, to read when it flipped)
    bool convFlipTold = false; // (Hades: ... given to CDVConvertStep)
    bool kodiFlipTold = false; // (Hades: ... given to CFlipChain)
    if (rendered)
    {
      // Hades: before the fence of the frame, which stands for all of its GPU work
      ClearStereoGap();
      InterleaveStereoRows();
#if defined(EGL_ANDROID_native_fence_sync) && defined(EGL_KHR_fence_sync)
      if (fenced)
      {
        int fd = m_DRM->TakeOutFenceFd();
        if (fd != -1)
        {
#ifdef HAVE_DVBRIDGE
          // Hades: (EGL takes this fence; a copy of it says when that flip came, CPresentLag; and,
          // for Dolby Vision sent as HDR10+, where the vblanks are: m_dvPlusClock)
          if (m_videoLagPendingNs > 0 || m_dvPlusOn == 1 || m_convStep.WantsFlips() ||
              m_kodiFlips.WantsFlips(kodiDrawn >= 0))
            lagFd = dup(fd);
#endif
          m_eglFence->CreateKMSFence(fd);
          m_eglFence->WaitSyncGPU();
        }

        m_eglFence->CreateGPUFence();
      }
#endif

      if (!SwapOutputBuffers())
      {
        CEGLUtils::Log(LOGERROR, "eglSwapBuffers failed");
        throw std::runtime_error("eglSwapBuffers failed");
      }

#if defined(EGL_ANDROID_native_fence_sync) && defined(EGL_KHR_fence_sync)
      if (fenced)
      {
        int fd = m_eglFence->FlushFence();

        // Hades: the flip of the frame before, for a bounded time. One that never comes used to
        // stop Kodi here for good, with nothing on the screen (FlipStalled()). The fence of this
        // frame goes to its own commit, after that: a commit that FlipStalled() makes would
        // take it (and close it).
        if (m_eglFence->WaitSyncCPU(FLIP_STALL_WAIT))
        {
          FlipCame();
#ifdef HAVE_DVBRIDGE
          // Hades: when the flip of the frame before came, against the player's clock (it has
          // come: the copy of its fence is read at once, and closed)
          if (lagFd >= 0)
          {
            int64_t flippedNs = 0;
            const bool flipRead = WaitFence(std::exchange(lagFd, -1), 0, &flippedNs);
            // Hades: and whether the new picture of Dolby Vision rebuilt that it carried missed its refresh
            // (CDVConvertStep)
            m_convStep.Flipped(flipRead ? flippedNs : 0, DVRefreshPeriodMs());
            convFlipTold = true;
            // Hades: ... and whether a picture of Kodi's renderer that it carried missed its refresh (CFlipChain)
            KodiFlipTold(flipRead ? flippedNs : 0, kodiDrawn >= 0);
            kodiFlipTold = true;
            if (flipRead && flippedNs > 0 && m_videoLagPendingNs > 0)
            {
              m_videoLag.Add(CPresentLag::Way::ORDINARY, m_videoLagPendingNs, flippedNs);
              m_videoAv.Add(CPresentLag::Way::ORDINARY, m_videoAvPendingNs, flippedNs,
                            ChosenAvSettings());
              MeasuredAdd(CMeasuredLatency::Way::ORDINARY, m_videoModelPendingNs, flippedNs);
            }
            // (Hades: the vblank it came at anchors the grid of the next ones; a time that cannot
            // be read takes the anchor away)
            if (m_dvPlusOn == 1)
              m_dvPlusClock.Flipped(flippedNs, DVPlusPeriodNs());
          }
#endif
        }
        else
        {
#ifdef HAVE_DVBRIDGE
          m_dvPlusClock.Lost(); // (Hades: a flip that did not come times nothing)
#endif
          if (FlipStalled())
            async = false;
        }
        m_DRM->SetInFenceFd(fd);
      }
#endif
    }
    if (lagFd >= 0)
      close(lagFd);
#ifdef HAVE_DVBRIDGE
    // Hades: a pass whose flip before was not read breaks the chain of flips (CDVConvertStep::Flipped())
    if (!convFlipTold && m_convStep.WantsFlips())
      m_convStep.Flipped(0, DVRefreshPeriodMs());
    // (Hades: ... and so does it of the flips of Kodi's renderer: CFlipChain)
    if (!kodiFlipTold && m_kodiFlips.WantsFlips(kodiDrawn >= 0))
      KodiFlipTold(0, kodiDrawn >= 0);
#endif

    // Hades: an output that FlipStalled() turned off and could not turn on again
    if (m_flipOutputOff)
      FlipOutputOn();
#ifdef HAVE_DVBRIDGE
    // Hades: a commit that changes the mode moves the vblanks: the flips before it count no more
    if (const auto atomic = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
        atomic && atomic->ModesetPending())
      m_dvPlusClock.Lost();
#endif
    CWinSystemGbm::FlipPage(rendered, videoLayer, async);
#ifdef HAVE_DVBRIDGE
    // Hades: the new picture of Dolby Vision rebuilt that this commit carries, if any (CDVConvertStep)
    m_convStep.Committed(std::exchange(m_convStepDrawn, CDVConvertStep::Frame()));
    // Hades: ... and the picture of Kodi's renderer that it carries, if any (CFlipChain)
    m_kodiFlips.Committed(kodiDrawn);
#endif
    // Hades: with Kodi's own buffers, the next frame is drawn into one that Kodi does not hold for
    // the screen, now that it has given back what it gives back (COwnScanout)
    BindOwnBack();
    TellWindowBuffers();
#ifdef HAVE_DVBRIDGE
    // Hades: the frame of this commit, whose flip comes before the next commit (async), or came
    // with this one, which waited for it (CPresentLag); a line a minute while a video plays
    m_videoLagPendingNs = m_videoAvPendingNs = m_videoModelPendingNs = 0;
    if (m_lagFrameNs > 0)
    {
      if (async)
      {
        m_videoLagPendingNs = m_lagFrameNs;
        m_videoAvPendingNs = m_lagFrameSoundNs;
        m_videoModelPendingNs = m_lagFrameModelNs;
      }
      else
      {
        const int64_t flippedNs = SteadyNowNs();
        m_videoLag.Add(CPresentLag::Way::ORDINARY, m_lagFrameNs, flippedNs);
        m_videoAv.Add(CPresentLag::Way::ORDINARY, m_lagFrameSoundNs, flippedNs,
                      ChosenAvSettings());
        MeasuredAdd(CMeasuredLatency::Way::ORDINARY, m_lagFrameModelNs, flippedNs);
      }
    }
    VideoLagReport();
    // (Hades: a commit that the driver refused went out as the one before it, without the change
    // of mode that it may carry)
    {
      const auto atomic = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
      const bool fellBack = atomic && atomic->LastCommitRefused();
      HeldModeChangeCommitted(!fellBack, false, fellBack);
    }
    // Hades: the depth and the format at which HDR leaves (and a Dolby Vision picture rebuilt
    // as HDR10 with it), once its signalling has gone out (the commit above carried it, or one
    // before it did); asked again when the signalling changes. Not during native Dolby Vision:
    // the tunnel is no HDR output.
    const KODI::UTILS::Eotf eotf = GetEotf();
    if (eotf != m_outDepthEotf)
    {
      m_outDepthEotf = eotf;
      ResetOutputDepth();
    }
    const bool hdrOut = (eotf == KODI::UTILS::Eotf::PQ || eotf == KODI::UTILS::Eotf::HLG) &&
                        !m_outputHandover.HoldsOutput() && !m_dvSignalling;
    if (hdrOut)
    {
      if (DVDepth expected = DVDepth::UNKNOWN;
          m_outDepth.compare_exchange_strong(expected, DVDepth::PENDING))
        m_outDepthWaits = 0;
      if (m_outDepth == DVDepth::PENDING)
        ProbeOutputDepth();
      // Hades (2.0): ... and once it has its answer, RGB at 12 bits from buffers of 16-bit
      // components where DeepRgb.h says so (once for each answer: ResetOutputDepth())
      else if (!m_deepRgbAsked)
        DeepRgbAsk();
    }
    else if (eotf == KODI::UTILS::Eotf::TRADITIONAL_SDR && !m_outputHandover.HoldsOutput() &&
             !m_dvSignalling)
      ProbeHdr10DepthAhead();
    // Hades (2.0): ... given up where HDR is not what goes out (asked again with the next answer)
    if (!hdrOut)
      DeepRgbFollow(false, "no HDR goes out");
    // Hades (2.0): ... and Kodi's dither into the 8 bits of an Intel link, for the renderer's
    // next picture (LinkDither.h)
    LinkDitherDecide(hdrOut);
#endif
  }
  else
  {
    KODI::TIME::Sleep(10ms);
  }

  CheckFloatOutput(rendered);
  SendDisplayReset();
}

void CWinSystemGbmGLESContext::ClearStereoGap()
{
  auto& gfx = GetGfxContext();
  const RenderStereoMode mode = gfx.GetStereoMode();
  if (mode != RenderStereoMode::SPLIT_HORIZONTAL && mode != RenderStereoMode::SPLIT_VERTICAL)
    return;
  // one eye, as CGraphicContext::StereoCorrection() places the eyes
  const RESOLUTION_INFO eye = gfx.GetResInfo();
  const bool topAndBottom = mode == RenderStereoMode::SPLIT_HORIZONTAL;
  const auto gap = STEREO_GAP::GapOf(topAndBottom, !topAndBottom, eye.iWidth, eye.iHeight,
                                     eye.iBlanking, m_width, m_height);
  if (!gap)
    return;
  STEREO_GAP::Clear(*gap);
  const std::array<int, 6> told{static_cast<int>(mode), eye.iWidth, eye.iHeight,
                                eye.iBlanking,          m_width,    m_height};
  if (told != m_stereoGapTold)
  {
    m_stereoGapTold = told;
    CLog::Log(LOGINFO,
              "3D: the {} {} between the two eyes ({}x{} each, in {}x{}), which no eye is drawn "
              "on, are made black before each frame goes out",
              eye.iBlanking, topAndBottom ? "lines" : "columns", eye.iWidth, eye.iHeight, m_width,
              m_height);
  }
}

void CWinSystemGbmGLESContext::SendDisplayReset()
{
#ifdef HAVE_DVBRIDGE
  const bool due = DisplayResetDue(DVBRIDGE::VideoNumber());
#else
  const bool due = DisplayResetDue(0);
#endif
  if (due)
  {
    m_dispReset = false;
#ifdef HAVE_DVBRIDGE
    // Hades: ... after the Dolby Vision signal set up with the change of mode (CDVStartSignal)
    if (std::exchange(m_dvStartReset, false))
    {
      // (the video has CDVStartSignal::WAIT_MS from here to take the signal; the clock of
      // NowMs(), defined further down)
      m_dvStart.DisplayBack(std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count());
      CLog::Log(LOGINFO,
                "DVBridge: VideoPlayer and the audio engine are told that the display is back {:.0f} "
                "ms after the Dolby Vision signal went out with the change of mode",
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                          m_dvStartAt)
                    .count());
    }
#endif
    CWinSystemGbm::OnResetDisplay();
  }
}

bool CWinSystemGbmGLESContext::FlipStalled()
{
  // A flip that never comes. Seen once with nvidia-drm, after a change of mode in which the
  // driver lost the notification of the display engine ("Lost display notification ...;
  // continuing"): no flip came after it, and Kodi waited for one for good, with no picture and
  // no way to reach it but the power switch. The kernel takes a commit that does not wait only
  // once the flip before it has come (EBUSY otherwise). One that waits is applied at once, and
  // nvidia-drm completes the flips that have not come after 3 s ("Flip event timeout on head"),
  // which signals their fences: Kodi goes on. When flips still do not come after that, the
  // output is turned off and on again, as when the screen is blanked and woken, which sets the
  // display engine and the link up again. (With the drivers that use the kernel's helpers, a
  // commit that waits first waits for the GPU to finish the frame, and the GPU waits for the flip
  // before it, WaitSyncGPU(): there a flip that never comes still stops Kodi, now in the commit.)
  // An output that is off on purpose (blanked) has no flip to wait for, and none is made to come.
  // (Only atomic commits bring a fence of their flip.)
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm || !drm->IsActive())
    return false;
  const auto now = std::chrono::steady_clock::now();
  // Hades: from the second stall in a row, and again while the flips still do not come, after 1,
  // 2, 4 ... 64 s (CFlipStallRecovery). Whether the output came on again is known only from the
  // flips: nvidia-drm takes a modeset that it then fails to apply, and says nothing of it.
  const bool reset = m_flipRecovery.Stalled(now);
  const unsigned int seen = m_flipRecovery.Seen();
  // (Hades: a new failure may go to a TMDS mode again: FallBackToTmdsMode())
  if (m_flipRecovery.Stalls() == 1)
    m_frlFellBackHere = false;
  // The first 20, then one in 100, and every one that turns the output off and on: while the
  // display engine does not come back, every frame stalls
  if (seen <= 20 || seen % 100 == 0 || reset)
    CLog::Log(LOGERROR,
              "The flip of the frame before did not come within {} ms ({} in a row, {} since "
              "Kodi started): {}",
              FLIP_STALL_WAIT.count(), m_flipRecovery.Stalls(), seen,
              reset ? StringUtils::Format(
                          "the output is turned off and on again ({} in this failure; again in "
                          "{} s at the earliest if flips still do not come), and the commit of "
                          "this frame waits",
                          m_flipRecovery.ResetsHere(),
                          std::chrono::duration_cast<std::chrono::seconds>(m_flipRecovery.Wait())
                              .count())
                    : std::string("the commit of this frame waits (the driver then completes the "
                                  "flips that have not come)"));
  // Hades: what is said of it reaches the disk, with the kernel's lines, though the PC may have to
  // be switched off next
  if (seen <= 20 || seen % 100 == 0 || reset)
    SyncLogsToDisk("the flips stall");
  // Hades: after a change of mode to HDMI FRL, the menus go to a mode over TMDS instead of the
  // output being turned off and on in the mode that did not come back (FrlModeChange.h)
  if (reset && FallBackToTmdsMode(now))
    return true;
  if (reset)
  {
    // The output off first: that commit waits, and the flips that have not come are completed
    // with it, and the fences that the GPU waits for (WaitSyncGPU()) with them. Only then are the
    // display resources told that the display is lost, as for a change of mode: a renderer that
    // is flushed for it waits for the GPU (glFinish()), which would wait for good before. They are
    // told that it is back once the configured delay has passed (SendDisplayReset()).
    // (Hades: whether the output is on is what the kernel says of the CRTC now, not Kodi's cache
    // of the properties, which holds what Kodi asked for)
    const auto on = [&drm]
    { return drm->GetCrtc() && drm->GetCrtc()->ReadPropertyValue("ACTIVE").value_or(0) != 0; };
    Hide();
    // When the driver did not take the output off, nothing has completed the flips: the display
    // resources are not told (the commit of this frame, which waits, completes them)
    if (!on())
      OnLostDevice();
    else
      CLog::Log(LOGERROR, "The output could not be turned off: the commit of this frame waits");
    Show(true);
    // The driver can refuse to turn it on (Kodi then commits what it had, the output off, and does
    // not ask again): it is asked again until it is on (FlipOutputOn())
    if (!on())
    {
      CLog::Log(LOGERROR, "The output could not be turned on again: it is asked to again, after "
                          "1 s and then less often, up to once a minute");
      m_flipOutputOff = true;
      m_flipOutputTry = now;
      m_flipOutputWait = 1s;
      drm->AllowModeset();
    }
    StartDisplayReset();
  }
  return true;
}

bool CWinSystemGbmGLESContext::FallBackToTmdsMode(std::chrono::steady_clock::time_point now)
{
  namespace FRL = KODI::WINDOWING::GBM::FRL_MODE_CHANGE;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  // (only nvidia-drm says the link: NV_OUTPUT_LINK)
  if (!connector || !connector->SupportsProperty("NV_OUTPUT_LINK"))
    return false;
  const bool overFrl = HOTPLUG_RELINK::LinkOf(connector->ReadPropertyValue("NV_OUTPUT_LINK")) ==
                       HOTPLUG_RELINK::Link::FRL;
  auto& gfx = GetGfxContext();
  const RESOLUTION_INFO current = gfx.GetResInfo(gfx.GetVideoResolution());
  const auto modeOf = [](const RESOLUTION_INFO& info)
  {
    FRL::Mode mode;
    mode.width = info.iScreenWidth;
    mode.height = info.iScreenHeight;
    mode.refresh = info.fRefreshRate;
    mode.interlaced = (info.dwFlags & D3DPRESENTFLAG_INTERLACED) != 0;
    mode.stereo = (info.dwFlags & (D3DPRESENTFLAG_MODE3DSBS | D3DPRESENTFLAG_MODE3DTB)) != 0;
    return mode;
  };
  // (the clock of the mode of each resolution: its strId is the place of its mode among the
  // connector's, CDRMUtils::GetConnectorModes())
  const std::vector<drmModeModeInfo> connectorModes = drm->GetConnectorModes();
  CDisplaySettings& display = CDisplaySettings::GetInstance();
  std::vector<FRL::Mode> modes;
  std::vector<RESOLUTION> ids;
  for (int i = RES_CUSTOM; i < static_cast<int>(display.ResolutionInfoSize()); ++i)
  {
    const RESOLUTION_INFO& info = display.GetResolutionInfo(i);
    FRL::Mode mode = modeOf(info);
    char* end = nullptr;
    const long place = std::strtol(info.strId.c_str(), &end, 10);
    if (!info.strId.empty() && end && *end == '\0' && place >= 0 &&
        place < static_cast<long>(connectorModes.size()))
      mode.clockKHz = connectorModes[static_cast<size_t>(place)].clock;
    modes.push_back(mode);
    ids.push_back(static_cast<RESOLUTION>(i));
  }
  const auto pick = FRL::PickTmdsMode(modes, modeOf(current));
  // (the last change of mode that the driver took, whichever way it went out: the end of native
  // Dolby Vision, which has hung too, goes out from SetFullScreen(), not FlipPage())
  const auto lastModeset = drm->LastModesetAt();
  const auto since = lastModeset
                         ? std::optional<std::chrono::steady_clock::duration>(now - *lastModeset)
                         : std::nullopt;
  if (FRL::Fallback(overFrl, since, pick.has_value(), m_frlFellBackHere, m_frlFallbacks) !=
      FRL::Action::TMDS_MODE)
  {
    if (overFrl)
      CLog::Log(LOGINFO,
                "The flips stall over HDMI FRL: the output is turned off and on again in its mode "
                "({}; the menus go to a TMDS mode only within {} s of a change of mode, once in "
                "each failure and {} times while Kodi runs, where one of the same size is there: "
                "{} s since the last change of mode, {}, {} times so far)",
                current.strMode,
                std::chrono::duration_cast<std::chrono::seconds>(FRL::AFTER_MODESET).count(),
                FRL::MAX_FALLBACKS,
                since ? std::chrono::duration_cast<std::chrono::seconds>(*since).count() : -1,
                pick ? "one found" : "none found", m_frlFallbacks);
    return false;
  }
  m_frlFellBackHere = true;
  ++m_frlFallbacks;
  // (Hades: the mode set of the TMDS mode does not ask to keep FRL, FrlKeep.h: until the output is
  // over TMDS, Kodi asks for nothing to be kept)
  m_frlKeepBlocked = true;
  const RESOLUTION to = ids[*pick];
  const RESOLUTION_INFO& toInfo = display.GetResolutionInfo(to);
  const auto text = [](const RESOLUTION_INFO& info)
  { return StringUtils::Format("{}x{} @ {:.2f} Hz", info.iScreenWidth, info.iScreenHeight,
                               info.fRefreshRate); };
  CLog::Log(LOGWARNING,
            "The flips have not come back since the change of mode to {} over HDMI FRL {} s ago: "
            "the menus go to {}, which goes over TMDS, so that the picture comes back ({} of at "
            "most {} times while Kodi runs). The resolution chosen in Settings stays {}: the next "
            "video, and the next start, go back to it (FrlModeChange.h)",
            text(current), since ? std::chrono::duration_cast<std::chrono::seconds>(*since).count() : 0,
            text(toInfo), m_frlFallbacks, FRL::MAX_FALLBACKS, text(current));
  SyncLogsToDisk("the menus go to a TMDS mode");
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_SETVIDEORESOLUTION, static_cast<int>(to), 1);
  std::string notice = CGUIUtils::GetHadesString(62300, 54305);
  StringUtils::Replace(notice, "{0}", text(current));
  StringUtils::Replace(notice, "{1}", text(toInfo));
  CGUIDialogKaiToast::QueueNotification(
      CGUIDialogKaiToast::Warning,
      CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(14220), notice, 10000);
  return true;
}

void CWinSystemGbmGLESContext::SyncLogsToDisk(const char* why)
{
  const auto now = std::chrono::steady_clock::now();
  if (m_logsSyncedAt != std::chrono::steady_clock::time_point{} &&
      now - m_logsSyncedAt < std::chrono::seconds(5))
    return;
  m_logsSyncedAt = now;
  // (the file that CLog::Initialize() opens: the application's name in lower case, in the log path)
  std::string app = CCompileInfo::GetAppName();
  StringUtils::ToLower(app);
  const std::string file =
      URIUtils::AddFileToFolder(CSpecialProtocol::TranslatePath("special://logpath"), app + ".log");
  CLog::Log(LOGINFO,
            "{} and the journal are written to disk now ({}), so that what follows is kept if the "
            "PC has to be switched off",
            file, why);
  std::thread(
      [file]()
      {
        const int fd = open(file.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd >= 0)
        {
          fsync(fd);
          close(fd);
        }
        // journald writes what it has to the disk and syncs it (its kernel lines with it)
        char journalctl[] = "journalctl";
        char sync[] = "--sync";
        char* argv[] = {journalctl, sync, nullptr};
        pid_t pid = 0;
        if (posix_spawnp(&pid, "journalctl", nullptr, nullptr, argv, environ) == 0)
        {
          int status = 0;
          waitpid(pid, &status, 0);
        }
      })
      .detach();
}

void CWinSystemGbmGLESContext::FlipCame()
{
  const unsigned int stalls = m_flipRecovery.Stalls();
  if (!m_flipRecovery.Came(std::chrono::steady_clock::now()))
    return;
  CLog::Log(LOGINFO,
            "Flips come again: none has stalled for {} s since the last of {} in a row (the "
            "output was turned off and on again {} times since Kodi started)",
            std::chrono::duration_cast<std::chrono::seconds>(CFlipStallRecovery::WINDOW).count(),
            stalls, m_flipRecovery.Resets());
}

void CWinSystemGbmGLESContext::OutputLeftOff()
{
  m_flipOutputOff = true;
  m_flipOutputTry = std::chrono::steady_clock::now();
  m_flipOutputWait = 1s;
}

void CWinSystemGbmGLESContext::TellWindowBuffers()
{
  // (the window of this output: a new one, made for another size, is said again)
  auto& surface = m_GBM->GetDevice().GetSurface();
  const size_t held = surface.MostHeld();
  if (held == 0 || m_windowBuffersTold == &surface)
    return;
  m_windowBuffersTold = &surface;
  const char* backend = gbm_device_get_backend_name(m_GBM->GetDevice().Get());
  // A frame presented a frame ahead is drawn while the buffer on the screen and the one queued
  // for its flip are kept: a third one (NVIDIA's egl-gbm gave two before nvidia_egl-gbm-9001)
  CLog::Log(LOGINFO, "GBM: the window lets Kodi hold {} of its buffers at once (GBM backend {}): {}",
            held, backend ? backend : "unknown",
            held >= 3 ? "a frame can be drawn while the one on the screen and the one queued for "
                        "its flip are kept"
                      : "a frame is drawn only once the flip of the one before has come, and "
                        "Dolby Vision is never presented a frame ahead on this output");
}

void CWinSystemGbmGLESContext::FlipOutputOn()
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  // meant to be off now (blanked): it is not turned on
  if (!drm || !drm->IsActive())
  {
    m_flipOutputOff = false;
    return;
  }
  // (Hades: what the kernel says of the CRTC now; flips that still do not come once it says so are
  // met by FlipStalled())
  if (drm->GetCrtc() && drm->GetCrtc()->ReadPropertyValue("ACTIVE").value_or(0) != 0)
  {
    CLog::Log(LOGINFO, "The output is on again");
    m_flipOutputOff = false;
    return;
  }
  // 1, 2, 4 ... 60 s apart: each refusal is logged by the commit (with what it asked for)
  const auto now = std::chrono::steady_clock::now();
  if (now - m_flipOutputTry < m_flipOutputWait)
    return;
  m_flipOutputTry = now;
  m_flipOutputWait = std::min<std::chrono::steady_clock::duration>(2 * m_flipOutputWait, 60s);
  // the commit of this frame asks for it, with its mode, and waits
  drm->AllowModeset();
}

namespace
{
// Hades: the outputs of a graphics device as the kernel has them now: connected or not, and the
// bytes of their EDID (the kernel can give a new EDID the id of an earlier one). probe: as a probe
// finds them (drmModeGetConnector()), or as the kernel last found them (...Current()).
std::map<uint32_t, std::pair<bool, std::vector<uint8_t>>> OutputsOfDevice(int fd, bool probe)
{
  std::map<uint32_t, std::pair<bool, std::vector<uint8_t>>> outputs;
  drmModeResPtr resources = drmModeGetResources(fd);
  if (!resources)
    return outputs;
  for (int i = 0; i < resources->count_connectors; ++i)
  {
    drmModeConnectorPtr connector = probe ? drmModeGetConnector(fd, resources->connectors[i])
                                          : drmModeGetConnectorCurrent(fd, resources->connectors[i]);
    if (!connector)
      continue;
    std::vector<uint8_t> edid;
    for (int p = 0; p < connector->count_props; ++p)
    {
      drmModePropertyPtr property = drmModeGetProperty(fd, connector->props[p]);
      if (!property)
        continue;
      const bool isEdid = std::strcmp(property->name, "EDID") == 0;
      drmModeFreeProperty(property);
      if (!isEdid)
        continue;
      if (connector->prop_values[p])
      {
        if (drmModePropertyBlobPtr blob =
                drmModeGetPropertyBlob(fd, static_cast<uint32_t>(connector->prop_values[p])))
        {
          const auto* bytes = static_cast<const uint8_t*>(blob->data);
          edid.assign(bytes, bytes + blob->length);
          drmModeFreePropertyBlob(blob);
        }
      }
      break;
    }
    outputs[connector->connector_id] = {connector->connection == DRM_MODE_CONNECTED,
                                        std::move(edid)};
    drmModeFreeConnector(connector);
  }
  drmModeFreeResources(resources);
  return outputs;
}

// Hades: the PCI device of a DRM device, as sysfs has it ("" where it cannot be read)
std::string PciDeviceOf(int drmFd)
{
  struct stat st = {};
  if (fstat(drmFd, &st) != 0 || !S_ISCHR(st.st_mode))
    return {};
  const std::string link = StringUtils::Format("/sys/dev/char/{}:{}/device", major(st.st_rdev),
                                               minor(st.st_rdev));
  char* real = realpath(link.c_str(), nullptr);
  if (!real)
    return {};
  std::string device = real;
  free(real);
  return device;
}

// Hades: the i2c adapter that the NVIDIA kernel module registers for one I2C port of the GPU of a
// PCI device (nv-i2c.c: "NVIDIA i2c adapter <port> at <bus>:<slot>.<function>", a child of the PCI
// device): its number, the N of /dev/i2c-N; -1 where there is none, or more than one. Only names
// in sysfs are read: no bus is touched.
int NvidiaI2cAdapter(const std::string& device, unsigned int port)
{
  if (device.empty())
    return -1;
  const std::string want = StringUtils::Format("NVIDIA i2c adapter {} at ", port);
  DIR* dir = opendir("/sys/bus/i2c/devices");
  if (!dir)
    return -1;
  int found = -1;
  bool twice = false;
  while (const dirent* entry = readdir(dir))
  {
    int number = -1;
    char tail = 0;
    if (std::sscanf(entry->d_name, "i2c-%d%c", &number, &tail) != 1 || number < 0)
      continue;
    const std::string path = std::string("/sys/bus/i2c/devices/") + entry->d_name;
    char* adapter = realpath(path.c_str(), nullptr);
    if (!adapter)
      continue;
    const std::string where = adapter;
    free(adapter);
    const auto slash = where.rfind('/');
    if (slash != device.size() || where.compare(0, slash, device) != 0)
      continue;
    std::ifstream file(path + "/name");
    std::string name;
    std::getline(file, name);
    if (name.rfind(want, 0) != 0)
      continue;
    twice = twice || found >= 0;
    found = number;
  }
  closedir(dir);
  return twice ? -1 : found;
}

// Hades: reads through /dev/i2c-N, and nothing else: a byte at an offset (SMBus "read byte data":
// the offset written to the register pointer of the device, then the byte read), or 32 bytes from
// one (SMBus "I2C block read"). The NVIDIA module makes each transfer under the locks of its
// resource manager (rm_i2c_transfer()), as its own reads of the display.
class CI2cRead
{
public:
  explicit CI2cRead(int adapter)
  {
    const std::string path = StringUtils::Format("/dev/i2c-{}", adapter);
    m_fd = open(path.c_str(), O_RDWR | O_CLOEXEC);
    unsigned long funcs = 0;
    if (m_fd < 0 || ioctl(m_fd, I2C_FUNCS, &funcs) != 0)
      m_error = errno;
    else
      m_funcs = funcs;
  }
  ~CI2cRead()
  {
    if (m_fd >= 0)
      close(m_fd);
  }
  CI2cRead(const CI2cRead&) = delete;
  CI2cRead& operator=(const CI2cRead&) = delete;

  bool Byte(uint8_t address, uint8_t offset, uint8_t& value)
  {
    if (!(m_funcs & I2C_FUNC_SMBUS_READ_BYTE_DATA))
      return Refused();
    i2c_smbus_data data = {};
    if (!Transfer(address, offset, I2C_SMBUS_BYTE_DATA, data))
      return false;
    value = data.byte;
    return true;
  }
  bool Block32(uint8_t address, uint8_t offset, uint8_t* out)
  {
    if (!(m_funcs & I2C_FUNC_SMBUS_READ_I2C_BLOCK))
      return Refused();
    i2c_smbus_data data = {};
    data.block[0] = 32;
    if (!Transfer(address, offset, I2C_SMBUS_I2C_BLOCK_DATA, data))
      return false;
    if (data.block[0] != 32)
    {
      m_error = EIO;
      return false;
    }
    std::memcpy(out, &data.block[1], 32);
    return true;
  }
  int Error() const { return m_error; }

private:
  bool Refused()
  {
    if (!m_error)
      m_error = EOPNOTSUPP;
    return false;
  }
  bool Transfer(uint8_t address, uint8_t offset, int size, i2c_smbus_data& data)
  {
    if (m_fd < 0)
      return false;
    if (ioctl(m_fd, I2C_SLAVE, static_cast<unsigned long>(address)) != 0)
    {
      m_error = errno;
      return false;
    }
    i2c_smbus_ioctl_data args = {};
    args.read_write = I2C_SMBUS_READ;
    args.command = offset;
    args.size = size;
    args.data = &data;
    if (ioctl(m_fd, I2C_SMBUS, &args) != 0)
    {
      m_error = errno;
      return false;
    }
    return true;
  }
  int m_fd = -1;
  unsigned long m_funcs = 0;
  int m_error = 0;
};

// Hades: the display's SCDC, read through the adapter of the DDC port of its connector, on a
// thread of its own (a transfer of the NVIDIA module waits for the locks of its resource manager,
// and an I2C transfer for the display): its EDID first (that the port is the connector's: the
// bytes that nvidia-drm has), then TMDS_Config and Config_1 (FRL_Rate), and for the log
// Scrambler_Status and Status_Flags_0. Only reads; only that bus.
HOTPLUG_RELINK::ScdcRead ReadScdcThrough(int adapter,
                                         std::string named,
                                         std::vector<uint8_t> edid,
                                         HOTPLUG_RELINK::Link link);

HOTPLUG_RELINK::ScdcRead ReadScdcOf(std::string device,
                                    unsigned int port,
                                    std::vector<uint8_t> edid,
                                    HOTPLUG_RELINK::Link link);

// Hades: ... while native Dolby Vision is on: a display that does not read the link is read twice
HOTPLUG_RELINK::ScdcRead ReadScdcTwiceOf(std::string device,
                                         unsigned int port,
                                         std::vector<uint8_t> edid,
                                         HOTPLUG_RELINK::Link link)
{
  return HOTPLUG_RELINK::ReadConfirmed(
      [&] { return ReadScdcOf(device, port, edid, link); },
      [](int64_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); });
}

HOTPLUG_RELINK::ScdcRead ReadScdcOf(std::string device,
                                    unsigned int port,
                                    std::vector<uint8_t> edid,
                                    HOTPLUG_RELINK::Link link)
{
  using namespace HOTPLUG_RELINK;
  const int adapter = NvidiaI2cAdapter(device, port);
  if (adapter < 0)
  {
    ScdcRead read;
    read.said = StringUtils::Format("its SCDC could not be read: the NVIDIA kernel module has no "
                                    "single i2c adapter for the DDC port {} of the connector, so "
                                    "whether the display lost the setup is not known",
                                    port);
    return read;
  }
  return ReadScdcThrough(adapter, StringUtils::Format("the DDC port {} of the connector", port),
                         std::move(edid), link);
}

// Hades: the i2c adapter of the DDC of a connector of a DRM device, as the kernel names it in sysfs
// (cardN-<connector>/ddc, drm_sysfs_connector_add() where the driver gives the connector its DDC:
// i915, xe, amdgpu): its number, the N of /dev/i2c-N; -1 where there is none. Only names are read.
int ConnectorDdcAdapter(int drmFd, const std::string& connectorName)
{
  struct stat st = {};
  if (connectorName.empty() || fstat(drmFd, &st) != 0 || !S_ISCHR(st.st_mode))
    return -1;
  const std::string card =
      StringUtils::Format("/sys/dev/char/{}:{}", major(st.st_rdev), minor(st.st_rdev));
  char* real = realpath(card.c_str(), nullptr);
  if (!real)
    return -1;
  const std::string cardPath = real;
  free(real);
  const std::string base = cardPath.substr(cardPath.rfind('/') + 1);
  const std::string ddc = cardPath + "/" + base + "-" + connectorName + "/ddc";
  char* target = realpath(ddc.c_str(), nullptr);
  if (!target)
    return -1;
  const std::string adapterPath = target;
  free(target);
  int number = -1;
  char tail = 0;
  if (std::sscanf(adapterPath.substr(adapterPath.rfind('/') + 1).c_str(), "i2c-%d%c", &number,
                  &tail) != 1 ||
      number < 0)
    return -1;
  return number;
}

HOTPLUG_RELINK::ScdcRead ReadScdcThrough(int adapter,
                                         std::string named,
                                         std::vector<uint8_t> edid,
                                         HOTPLUG_RELINK::Link link)
{
  using namespace HOTPLUG_RELINK;
  ScdcRead read;
  const char* const unknown = "so whether the display lost the setup is not known";
  CI2cRead i2c(adapter);
  std::vector<uint8_t> bytes(128);
  bool got = true;
  for (int offset = 0; got && offset < 128; offset += 32)
    got = i2c.Block32(EDID_ADDRESS, static_cast<uint8_t>(offset), bytes.data() + offset);
  if (!got)
  {
    read.said = StringUtils::Format(
        "its SCDC was not read: the EDID could not be read through i2c-{} ({}), {}", adapter,
        std::strerror(i2c.Error()), unknown);
    return read;
  }
  if (AdapterOfEdid({{adapter, bytes}}, edid) != adapter)
  {
    read.said = StringUtils::Format("its SCDC was not read: i2c-{} ({}) gives another EDID than "
                                    "the connector's, {}",
                                    adapter, named, unknown);
    return read;
  }
  uint8_t config = 0;
  uint8_t frl = 0;
  const bool configRead = i2c.Byte(SCDC_ADDRESS, SCDC_TMDS_CONFIG, config);
  const bool frlRead = i2c.Byte(SCDC_ADDRESS, SCDC_CONFIG_1, frl);
  uint8_t status = 0;
  uint8_t flags = 0;
  const bool more = i2c.Byte(SCDC_ADDRESS, SCDC_SCRAMBLER_STATUS, status) &&
                    i2c.Byte(SCDC_ADDRESS, SCDC_STATUS_FLAGS_0, flags);
  read.sink = SinkOf(link, configRead ? std::optional<uint8_t>(config) : std::nullopt,
                     frlRead ? std::optional<uint8_t>(frl) : std::nullopt,
                     more ? std::optional<uint8_t>(flags) : std::nullopt);
  if (configRead)
    read.config = config;
  if (more)
    read.flags = flags;
  const auto hex = [](bool ok, uint8_t value)
  {
    return ok ? StringUtils::Format("{:#04x}", static_cast<unsigned int>(value))
              : std::string("not read");
  };
  read.said = StringUtils::Format(
      "SCDC of the display, read through i2c-{} ({}), the link {}: "
      "TMDS_Config {}, Config_1 {}, Scrambler_Status {}, Status_Flags_0 {}: the display {}",
      adapter, named, Name(link), hex(configRead, config), hex(frlRead, frl), hex(more, status),
      hex(more, flags),
      read.sink == Sink::KEPT   ? "has the setup of the link"
      : read.sink == Sink::LOST ? "lost the setup of the link"
      : read.sink == Sink::NOT_LOCKED
          ? "has the setup of the link, but not its clock or a channel locked: it does not read it"
          : "says nothing that can be read for this link");
  if (read.sink == Sink::UNKNOWN)
    read.said += StringUtils::Format(" ({}, {})", std::strerror(i2c.Error()), unknown);
  return read;
}
} // namespace

const std::string& CWinSystemGbmGLESContext::DriverName()
{
  if (m_relinkDriver.empty())
  {
    const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
    if (!drm)
      return m_relinkDriver; // (asked again: no device yet)
    if (drmVersionPtr version = drmGetVersion(drm->GetFileDescriptor()))
    {
      m_relinkDriver = version->name ? version->name : "?";
      drmFreeVersion(version);
    }
    else
      m_relinkDriver = "?";
  }
  return m_relinkDriver;
}

void CWinSystemGbmGLESContext::RelinkOutputFacts(HOTPLUG_RELINK::Facts& facts, int& bpc)
{
  bpc = 8;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector)
  {
    facts.on = false;
    return;
  }
  facts.on = drm->IsActive() && drm->GetCrtc() &&
             drm->GetCrtc()->ReadPropertyValue("ACTIVE").value_or(0) != 0;
  // (the depth and the link that NVKMS drives the connector with, where nvidia-drm says them:
  // NV_OUTPUT_BPC, nvidia-open-kernel-modules-9013, and NV_OUTPUT_LINK; 8 bits and the mode
  // otherwise)
  const auto said = connector->SupportsProperty("NV_OUTPUT_BPC")
                        ? connector->ReadPropertyValue("NV_OUTPUT_BPC")
                        : std::optional<uint64_t>{};
  bpc = said && *said >= 8 && *said <= 16 ? static_cast<int>(*said) : 8;
  const auto link = connector->SupportsProperty("NV_OUTPUT_LINK")
                        ? connector->ReadPropertyValue("NV_OUTPUT_LINK")
                        : std::optional<uint64_t>{};
  facts.link = HOTPLUG_RELINK::LinkOf(link);
  const drmModeModeInfo* mode = drm->GetSelectedMode();
  facts.tmdsKHz =
      mode ? HOTPLUG_RELINK::TmdsKHz(mode->clock, bpc, HOTPLUG_RELINK::FormatOf(link)) : 0;
  facts.sinceRelinkMs = m_relinkDone ? std::chrono::duration_cast<std::chrono::milliseconds>(
                                           std::chrono::steady_clock::now() - m_relinkAt)
                                           .count()
                                     : -1;
#ifdef HAVE_DVBRIDGE
  facts.nativeDV = m_outputHandover.HoldsOutput() && !m_dvMenus;
#endif
}

void CWinSystemGbmGLESContext::LookForRelink()
{
  // (two loads a frame while no hot-plug event came and no read is in flight)
  if (!m_displayWatch)
    return;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector)
    return;
  const int fd = drm->GetFileDescriptor();
  const bool nvidia = DriverName() == "nvidia-drm";
  // the outputs as the kernel last found them, with the first frame: what the first event is
  // compared with (only where the driver is one that this is for)
  if (nvidia && !m_relinkOutputsTaken)
  {
    m_relinkOutputs = OutputsOfDevice(fd, false);
    m_relinkOutputsTaken = true;
  }
  // A read of the display's SCDC in flight: its answer once it is there (a frame never waits for
  // it), with the output as it is then
  if (m_relinkRead.valid())
  {
    if (m_relinkRead.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
      return;
    const HOTPLUG_RELINK::ScdcRead read = m_relinkRead.get();
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - m_relinkReadAt)
                          .count();
    // (the first look of an event, made before anything is probed: the display kept the link, and
    // that is all; or it did not say so, and the outputs are probed and it is read again)
    const bool first = std::exchange(m_relinkReadFirst, false);
    if (first && !HOTPLUG_RELINK::ReadIsEnough(read.sink))
    {
      RelinkProbe(m_relinkFacts, false);
      return;
    }
    HOTPLUG_RELINK::Facts facts = m_relinkFacts;
    int bpc = 8;
    RelinkOutputFacts(facts, bpc);
    if (first)
    {
      facts.connected = true; // (it answered)
      m_relinkNotProbed = true;
    }
    facts.sink = read.sink;
    facts.readInNative = m_relinkFacts.nativeDV;
    facts.lossConfirmed = read.confirmed;
    RelinkDecide(facts, bpc,
                 took >= 1000 ? read.said + StringUtils::Format("; the read took {} ms", took)
                              : read.said);
    return;
  }
  // The outputs probed after an event, on a thread of their own: their answer once it is there (a
  // frame never waits for it), and the look goes on from them with the facts of the event
  if (m_relinkProbe.InFlight())
  {
    int64_t took = 0;
    std::optional<RelinkOutputs> outputs = m_relinkProbe.Take(took);
    if (!outputs)
      return;
    // (how long a probe of every output takes on nvidia-drm, which asks each display for its state
    // and EDID again, under the lock of NVKMS that a commit takes too: measured here, at INFO the
    // first time it takes a frame or more and each time it takes longer than ever before)
    const bool tell = took >= HOTPLUG_RELINK::PROBE_TELL_MS && took > m_relinkProbeLongestMs;
    m_relinkProbeLongestMs = std::max(m_relinkProbeLongestMs, took);
    CLog::Log(tell ? LOGINFO : LOGDEBUG,
              "Hot-plug: the {} connectors of the graphics card were probed in {} ms, on a thread "
              "of their own (a frame does not wait for it)",
              outputs->size(), took);
    m_relinkNotProbed = false;
    if (std::exchange(m_relinkProbeOnly, false))
      m_relinkOutputs = std::move(*outputs); // (no event: what the next one is compared with)
    else
      RelinkWithOutputs(m_relinkProbeFacts, &*outputs);
    return;
  }
  const unsigned int hotplugs = m_displayWatch->Hotplugs();
  if (hotplugs == m_relinkHotplugs)
  {
    if (m_relinkNotProbed)
    {
      auto& components = CServiceBroker::GetAppComponents();
      const auto player = components.GetComponent<CApplicationPlayer>();
      const auto power = components.GetComponent<CApplicationPowerHandling>();
      if (HOTPLUG_RELINK::OutputsRefreshed(true, !player || player->IsPlaying(),
                                           power ? power->GlobalIdleTime() * int64_t{1000} : 0))
        RelinkProbe({}, true);
    }
    return;
  }
  if (m_displayWatch->SinceHotplugMs() < HOTPLUG_RELINK::SETTLE_MS)
    return;
  m_relinkHotplugs = hotplugs;

  HOTPLUG_RELINK::Facts facts;
  facts.due = true;
  facts.sinceHotplugMs = m_displayWatch->SinceHotplugMs();
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
  facts.setting = !advanced || advanced->m_videoHotplugRelink;
  facts.nvidia = nvidia;
  facts.drivenAsHdmi = NVIDIA_DUAL_MODE::DrivenAsHdmi(
      connector->GetType(), connector->ReadPropertyValue(NVIDIA_DUAL_MODE::PROPERTY));
  if (!nvidia)
  {
    RelinkWithOutputs(facts, nullptr);
    return;
  }
  // The display in use is asked alone first, over its DDC bus, which holds up no frame; the outputs
  // are probed only where what it says does not end the look (HotplugRelink.h: FirstLook())
  int bpc = 8;
  RelinkOutputFacts(facts, bpc);
  const auto own = m_relinkOutputs.find(*connector->GetConnectorId());
  const auto port = connector->SupportsProperty("NV_DDC_I2C_PORT")
                        ? connector->ReadPropertyValue("NV_DDC_I2C_PORT")
                        : std::optional<uint64_t>{};
  const std::string device = PciDeviceOf(fd);
  const bool canRead = port && *port < HOTPLUG_RELINK::NO_DDC_PORT && !device.empty() &&
                       own != m_relinkOutputs.end() && !own->second.second.empty();
  switch (HOTPLUG_RELINK::FirstLook(facts, canRead))
  {
    case HOTPLUG_RELINK::First::NOTHING:
      facts.connected = true;
      m_relinkNotProbed = true;
      RelinkDecide(facts, bpc,
                   "whether the display is there now was not asked: nothing is done either way");
      return;
    case HOTPLUG_RELINK::First::READ:
      try
      {
        m_relinkFacts = facts;
        m_relinkReadAt = std::chrono::steady_clock::now();
        m_relinkRead =
            std::async(std::launch::async, ReadScdcOf, device, static_cast<unsigned int>(*port),
                       own->second.second, facts.link);
        m_relinkReadFirst = true;
        return;
      }
      catch (const std::system_error& error)
      {
        CLog::Log(LOGWARNING,
                  "Hot-plug: no thread could be started to read the SCDC of the display ({}): the "
                  "outputs are probed",
                  error.what());
      }
      break;
    case HOTPLUG_RELINK::First::PROBE:
      break;
  }
  RelinkProbe(facts, false);
}

void CWinSystemGbmGLESContext::RelinkProbe(const HOTPLUG_RELINK::Facts& facts, bool only)
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return;
  const int fd = drm->GetFileDescriptor();
  // The display in use as a probe finds it, and every other output of the device: an event
  // that another output explains is not taken as one of the display in use. The probe runs on a
  // thread of its own, with a descriptor of its own for the device (the same open file, so that
  // it probes as the DRM master; it stays valid if Kodi closes its own meanwhile): nvidia-drm asks
  // each display for its state and EDID again, which held the frame up for about 250 ms after
  // each change of mode with three displays connected (a picture skipped as late).
  const int probeFd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
  if (probeFd >= 0)
  {
    try
    {
      m_relinkProbeFacts = facts;
      m_relinkProbeOnly = only;
      m_relinkProbe.Start(
          [probeFd]
          {
            RelinkOutputs outputs = OutputsOfDevice(probeFd, true);
            close(probeFd);
            return outputs;
          });
      return;
    }
    catch (const std::system_error& error)
    {
      close(probeFd);
      CLog::Log(LOGWARNING,
                "Hot-plug: no thread could be started to probe the outputs ({}): they are "
                "probed by the thread that draws",
                error.what());
    }
  }
  else
    CLog::Log(LOGWARNING,
              "Hot-plug: no descriptor of the device for a probe of the outputs on a thread of "
              "its own ({}): they are probed by the thread that draws",
              std::strerror(errno));
  auto outputs = OutputsOfDevice(fd, true);
  m_relinkNotProbed = false;
  if (only)
    m_relinkOutputs = std::move(outputs);
  else
    RelinkWithOutputs(facts, &outputs);
}

void CWinSystemGbmGLESContext::RelinkWithOutputs(HOTPLUG_RELINK::Facts facts,
                                                 RelinkOutputs* probed)
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector)
    return;
  const int fd = drm->GetFileDescriptor();
  const uint32_t own = *connector->GetConnectorId();
  if (probed)
  {
    RelinkOutputs& outputs = *probed;
    const auto ownNow = outputs.find(own);
    const auto ownBefore = m_relinkOutputs.find(own);
    facts.connected = ownNow != outputs.end() && ownNow->second.first;
    const bool ownChanged = ownNow == outputs.end() || ownBefore == m_relinkOutputs.end() ||
                            ownNow->second != ownBefore->second;
    bool otherChanged = false;
    for (const auto& [id, state] : outputs)
    {
      if (id == own)
        continue;
      const auto before = m_relinkOutputs.find(id);
      if (before == m_relinkOutputs.end() || before->second != state)
        otherChanged = true;
    }
    for (const auto& [id, state] : m_relinkOutputs)
    {
      if (id != own && outputs.find(id) == outputs.end())
        otherChanged = true;
    }
    facts.otherOutputChanged = otherChanged && !ownChanged;
    m_relinkOutputs = std::move(outputs);
  }
  int bpc = 8;
  RelinkOutputFacts(facts, bpc);

  // What the display's SCDC says, where it can change the verdict: read on a thread of its own,
  // through the DDC port of the connector that nvidia-drm names (NV_DDC_I2C_PORT), and no other
  // bus (ReadScdcOf())
  if (HOTPLUG_RELINK::ScdcWanted(HOTPLUG_RELINK::Decide(facts)))
  {
    const char* const unknown = "so whether the display lost the setup is not known";
    const auto port = connector->SupportsProperty("NV_DDC_I2C_PORT")
                          ? connector->ReadPropertyValue("NV_DDC_I2C_PORT")
                          : std::optional<uint64_t>{};
    const auto ownNow = m_relinkOutputs.find(own);
    const std::string device = PciDeviceOf(fd);
    std::string why;
    if (!port)
      why = StringUtils::Format("its SCDC could not be read: nvidia-drm does not say the DDC port "
                                "of the connector (NV_DDC_I2C_PORT), {}",
                                unknown);
    else if (*port >= HOTPLUG_RELINK::NO_DDC_PORT)
      why = StringUtils::Format(
          "its SCDC could not be read: nvidia-drm knows no DDC port for the connector, {}",
          unknown);
    else if (ownNow == m_relinkOutputs.end() || ownNow->second.second.empty() || device.empty())
      why = StringUtils::Format("its SCDC could not be read: the EDID of the connector or its "
                                "graphics card could not be read, {}",
                                unknown);
    else
    {
      try
      {
        m_relinkFacts = facts;
        m_relinkReadAt = std::chrono::steady_clock::now();
        m_relinkRead = std::async(std::launch::async,
                                  facts.nativeDV ? ReadScdcTwiceOf : ReadScdcOf, device,
                                  static_cast<unsigned int>(*port), ownNow->second.second,
                                  facts.link);
        return;
      }
      catch (const std::system_error& error)
      {
        why = StringUtils::Format(
            "its SCDC could not be read: no thread could be started for it ({}), {}",
            error.what(), unknown);
      }
    }
    RelinkDecide(facts, bpc, why);
    return;
  }
  RelinkDecide(facts, bpc, std::string());
}

void CWinSystemGbmGLESContext::RelinkDecide(HOTPLUG_RELINK::Facts facts,
                                             int bpc,
                                             const std::string& scdc)
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector)
    return;
  const HOTPLUG_RELINK::Verdict verdict = HOTPLUG_RELINK::Decide(facts);
  // (Hades: the verdicts that say why nothing is done, at INFO once for each change)
  const std::optional<HOTPLUG_RELINK::Verdict> before = m_relinkVerdict;
  m_relinkVerdict = verdict;
  const std::string name = connector->GetName();
  if (verdict == HOTPLUG_RELINK::Verdict::RELINK_NATIVE)
  {
    CLog::Log(LOGINFO,
              "Hot-plug: the display of {} does not read the link after the event, with native "
              "Dolby Vision on ({}): native output is left, which sets the link up from scratch, "
              "and enters again {} ms after it (advancedsettings.xml: hotplugrelink)",
              name, scdc, HOTPLUG_RELINK::REENTER_MS);
    m_relinkDone = true;
    m_relinkAt = std::chrono::steady_clock::now();
#ifdef HAVE_DVBRIDGE
    DVRelinkTried(EndDVBridge());
#endif
    return;
  }
  if (verdict != HOTPLUG_RELINK::Verdict::RELINK)
  {
    if (const char* why = HOTPLUG_RELINK::Why(verdict))
      CLog::Log(HOTPLUG_RELINK::AtInfo(verdict, before) ? LOGINFO : LOGDEBUG,
                "Hot-plug: after the event, the output of {} is not turned off and on again: {}{}",
                name, why, scdc.empty() ? std::string() : " (" + scdc + ")");
    // Hades: the display's hot-plug that follows a change of mode (the LG C5 sends one about 2.3 s
    // after each): kodi.log and the journal go to the disk now, so that they are there if the
    // picture does not come back and the PC is switched off. An LG C5 has stayed black
    // twice while Kodi and the driver went on, no flip stalled (FlipStalled() syncs them then), and
    // the end of one kodi.log was lost with the power.
    if (const auto at = drm->LastModesetAt();
        at && std::chrono::steady_clock::now() - *at < std::chrono::seconds(15))
      SyncLogsToDisk("the display's hot-plug after a change of mode");
    return;
  }
  const drmModeModeInfo* mode = drm->GetSelectedMode();
  CLog::Log(LOGINFO,
            "Hot-plug: the display of {} is there again after the event, with the output on in "
            "{}x{} @ {} Hz over {} (pixel clock {} kHz, {} bpc): the output is turned off and on "
            "again once, so that the driver sets the link up from scratch and tells the display "
            "its setup again ({}; nvidia-drm does not after a hot-plug event; "
            "advancedsettings.xml: hotplugrelink)",
            name, mode ? mode->hdisplay : 0, mode ? mode->vdisplay : 0, mode ? mode->vrefresh : 0,
            HOTPLUG_RELINK::Name(facts.link), mode ? mode->clock : 0, bpc, scdc);
  m_relinkDone = true;
  m_relinkAt = std::chrono::steady_clock::now();
  const auto active = [&drm]
  { return drm->GetCrtc() && drm->GetCrtc()->ReadPropertyValue("ACTIVE").value_or(0) != 0; };
  // As when the screen is blanked and woken (and as FlipStalled() does): Hide() ends the menus in
  // Dolby Vision and what holds the output, and turns it off in a commit that waits; Show() turns
  // it on in the mode it had. A refusal of the first falls back to the request before it (the
  // output on): nothing changed then.
  Hide();
  const bool off = !drm->LastCommitRefused() && !active();
  Show(true);
  if (!off)
  {
    CLog::Log(LOGWARNING,
              "Hot-plug: turning the output of {} off was refused: it stays as it was", name);
    return;
  }
  if (active())
  {
    CLog::Log(LOGINFO, "Hot-plug: the output of {} is on again, set up from scratch", name);
    // (Hades: HDR of more than 8 bits that the parameters made is looked at again: HdrMoreBits.h)
    if (m_hdrOnOutput != HDR_MORE_BITS::Made::NOTHING)
    {
      m_hdrLockArmed = true;
      m_hdrLockAt = std::chrono::steady_clock::now();
    }
    return;
  }
  // The driver can refuse to turn it on: it is asked again with the frames after it, after 1 s
  // and then less often (FlipOutputOn()), as after a flip that did not come
  CLog::Log(LOGERROR,
            "Hot-plug: the output of {} could not be turned on again: it is asked to again, after "
            "1 s and then less often",
            name);
  drm->AllowModeset();
  OutputLeftOff();
}

void CWinSystemGbmGLESContext::ResendSignal()
{
  if (!std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
  {
    CLog::Log(LOGWARNING, "Signal sent again: asked for, and not possible with this graphics driver "
                          "(it takes no atomic commits)");
    return;
  }
  if (m_linkAgain.Ask(LINK_AGAIN::NowMs()))
    CLog::Log(LOGINFO, "Signal sent again: asked for");
}

// Hades: the signal sent to the display again because somebody asked for it (LinkAgain.h). As for a
// change of mode, the player and the audio engine are told that the display is lost and that it is
// back: the film waits where it is, and its sound is set up again with the picture.
void CWinSystemGbmGLESContext::LookForLinkAgain()
{
  if (!m_linkAgain.Asked())
    return;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return;
  using LINK_AGAIN::Step;
  const auto now = std::chrono::steady_clock::now();
  const auto sinceMs = [&now](std::chrono::steady_clock::time_point at)
  { return std::chrono::duration_cast<std::chrono::milliseconds>(now - at).count(); };
  LINK_AGAIN::Facts facts;
  facts.on = drm->IsActive();
  facts.busy = drm->ModesetPending() || DisplaySwitching() || m_flipOutputOff;
  if (const auto at = drm->LastModesetAt())
    facts.sinceChangeMs = sinceMs(*at);
  if (m_relinkDone && (facts.sinceChangeMs < 0 || sinceMs(m_relinkAt) < facts.sinceChangeMs))
    facts.sinceChangeMs = sinceMs(m_relinkAt);
#ifdef HAVE_DVBRIDGE
  facts.busy = facts.busy || LinkAgainBusy();
  facts.native = m_outputHandover.HoldsOutput();
#endif
  const Step step = m_linkAgain.Next(facts, LINK_AGAIN::NowMs());
  if (step == Step::NOTHING)
    return;
  if (step == Step::ASLEEP || step == Step::GIVEN_UP)
  {
    CLog::Log(LOGINFO, "Signal sent again: not done: {}",
              step == Step::ASLEEP
                  ? "the display is asleep, and turning it on sets its link up"
                  : "something else was changing the output all this time, which sets it up too");
    return;
  }
  const drmModeModeInfo* mode = drm->GetSelectedMode();
  CLog::Log(LOGINFO,
            "Signal sent again: the output of {} ({}, {}x{} @ {} Hz) is turned off for {} ms and on "
            "again{}",
            drm->GetConnector() ? drm->GetConnector()->GetName() : "none", DriverName(),
            mode ? mode->hdisplay : 0, mode ? mode->vdisplay : 0, mode ? mode->vrefresh : 0,
            LINK_AGAIN::OFF.count(),
            step == Step::NATIVE ? ": native output leaves for it, and enters again after it" : "");
  // (the display's hot-plug that may follow is its answer to this: LookForRelink())
  m_relinkDone = true;
  m_relinkAt = now;
#ifdef HAVE_DVBRIDGE
  if (step == Step::NATIVE)
  {
    // The one of a video goes on as after a display that lost the link (CNativeRelink). The menus
    // in Dolby Vision start again by themselves, a few seconds later, as after a sleep
    if (m_dvMenus)
    {
      DVMenusStop("the signal is sent again");
      m_wokeAt = now;
    }
    else
    {
      const bool restored = EndDVBridge();
      DVRelinkTried(restored);
    }
    m_linkAgain.Done(LINK_AGAIN::NowMs());
    return;
  }
  // (the menus in HDR10, and in SDR carried by it, end and start again the same way)
  DVMenusStop("the signal is sent again");
  m_wokeAt = now;
#endif
  const auto active = [&drm]
  { return drm->GetCrtc() && drm->GetCrtc()->ReadPropertyValue("ACTIVE").value_or(0) != 0; };
  Hide();
  const bool off = !drm->LastCommitRefused() && !active();
  if (off)
  {
    OnLostDevice();
    KODI::TIME::Sleep(LINK_AGAIN::OFF);
  }
  Show(true);
  m_linkAgain.Done(LINK_AGAIN::NowMs());
  if (!off)
  {
    CLog::Log(LOGWARNING, "Signal sent again: the driver refused to turn the output off: it stays as "
                          "it was");
    return;
  }
  StartDisplayReset();
  if (active())
  {
    // (HDR of more than 8 bits that the parameters made is looked at again: HdrMoreBits.h)
    if (m_hdrOnOutput != HDR_MORE_BITS::Made::NOTHING)
    {
      m_hdrLockArmed = true;
      m_hdrLockAt = std::chrono::steady_clock::now();
    }
    return;
  }
  // (as in RelinkDecide(): it is asked again with the frames after it, after 1 s and less often then)
  CLog::Log(LOGERROR, "Signal sent again: the output could not be turned on again: it is asked to "
                      "again, after 1 s and then less often");
  drm->AllowModeset();
  OutputLeftOff();
}

// Hades: what went out of HDR, as the depth question found it (ProbeOutputDepth()): where the
// parameters of nvidia-modeset made it (a format of more than 8 bits that NVKMS would not have
// chosen), the display is looked at a moment later (LookForHdrLock())
void CWinSystemGbmGLESContext::HdrMoreBitsWentOut(std::optional<uint64_t> link, unsigned int bpc)
{
  using namespace HDR_MORE_BITS;
  const auto format = HOTPLUG_RELINK::FormatOf(link);
  const std::string key = OutputModeKey();
  m_hdrOnOutput =
      key == m_hdrMoreBitsKey
          ? MadeOf(m_hdrMoreBitsAsked,
                   format ? std::optional<unsigned int>(static_cast<unsigned int>(*format))
                          : std::nullopt,
                   bpc)
          : Made::NOTHING;
  m_hdrLockKey = key;
  m_hdrLockLink = HOTPLUG_RELINK::LinkOf(link);
  m_hdrLockArmed = m_hdrOnOutput != Made::NOTHING;
  m_hdrLockAt = std::chrono::steady_clock::now();
}

// Hades: a link of deep colour above 340 MHz on an HDMI connector of i915 or xe (QueueLinkDepth()),
// and whether the display locked onto it: its SCDC, read CHECK_AFTER_MS after the mode set, through
// the DDC adapter of the connector that the kernel names (ConnectorDdcAdapter()), on a thread of its
// own. Not locked: 8 bits for this mode for the rest of the session, and the output turned off and
// on so that the driver sets it so now; the log says it, and what the display said either way.
// DeepColourLock.h.
void CWinSystemGbmGLESContext::LookForDeepLock()
{
  using namespace DEEP_LOCK;
  if (!m_deepLockArmed && !m_deepLockRead.valid())
    return;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  Check check;
  check.armed = m_deepLockArmed && OutputModeKey() == m_deepLockKey;
  check.sinceMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - m_deepLockAt)
                      .count();
  check.outputOn = connector && drm->IsActive() && drm->GetCrtc() &&
                   drm->GetCrtc()->ReadPropertyValue("ACTIVE").value_or(0) != 0;
  // (Hades: also while the outputs are probed after a hot-plug event, which reads their EDID over
  // the same buses: as when that probe was made by this thread)
  check.readInFlight = m_relinkRead.valid() || m_relinkProbe.InFlight() || m_hdrLockRead.valid() ||
                       m_deepLockRead.valid();
  std::string said;
  if (m_deepLockRead.valid())
  {
    if (m_deepLockRead.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
      return;
    const HOTPLUG_RELINK::ScdcRead read = m_deepLockRead.get();
    if (!check.armed)
      return; // (the output changed while it was read)
    check.readInFlight = false;
    check.lock = HDR_MORE_BITS::LockOf(read.flags, read.config, true);
    said = read.said;
  }
  const Step step = Next(check);
  if (step == Step::WAIT)
    return;
  const std::string where = m_deepLockKey;
  if (step == Step::DROP || !connector)
  {
    m_deepLockArmed = false;
    return;
  }
  if (step == Step::READ)
  {
    const int fd = drm->GetFileDescriptor();
    const int adapter = ConnectorDdcAdapter(fd, connector->GetName());
    const auto outputs = OutputsOfDevice(fd, false);
    const auto own = outputs.find(*connector->GetConnectorId());
    std::string why;
    if (adapter < 0)
      why = StringUtils::Format("the kernel names no DDC adapter of {} in sysfs",
                                connector->GetName());
    else if (own == outputs.end() || own->second.second.empty())
      why = "the EDID of the connector could not be read";
    else
    {
      try
      {
        m_deepLockRead = std::async(std::launch::async, ReadScdcThrough, adapter,
                                    StringUtils::Format("the DDC of {}", connector->GetName()),
                                    own->second.second, HOTPLUG_RELINK::Link::TMDS_SCRAMBLED);
        return;
      }
      catch (const std::system_error& error)
      {
        why = StringUtils::Format("no thread could be started for it ({})", error.what());
      }
    }
    CLog::Log(LOGINFO,
              "Output depth: whether the display locked onto deep colour above 340 MHz (\"max "
              "bpc\" {}) in {} is not known: its SCDC could not be read ({}); it stays so",
              m_deepLockBpc, where, why);
    m_deepLockArmed = false;
    return;
  }
  if (step == Step::KEEP || step == Step::UNKNOWN)
  {
    CLog::Log(LOGINFO, "Output depth: deep colour above 340 MHz (\"max bpc\" {}) in {} ({}){}",
              m_deepLockBpc, where, said,
              step == Step::KEEP ? ": the display locked onto it"
                                 : ": what the display locked onto cannot be told from it; it "
                                   "stays so");
    m_deepLockArmed = false;
    return;
  }

  // Step::STEP_DOWN
  m_deepCapped.insert(where);
  CLog::Log(LOGWARNING,
            "Output depth: the display did not lock onto deep colour above 340 MHz (\"max bpc\" "
            "{}) in {} ({}): for the rest of the session this mode goes out at 8 bits, which the "
            "port and the display take below 340 MHz, and the output is turned off and on so that "
            "the driver sets it so now (DeepColourLock.h)",
            m_deepLockBpc, where, said);
  m_deepLockArmed = false;
  // (the request that turns the output on again carries the depth asked for last,
  // RequeueOutputProperties(): 8 now)
  m_linkBpc = 8;
  // (as LookForHdrLock() does: the display's answer to it is taken as an echo of it)
  m_relinkDone = true;
  m_relinkAt = std::chrono::steady_clock::now();
  const auto active = [&drm]
  { return drm->GetCrtc() && drm->GetCrtc()->ReadPropertyValue("ACTIVE").value_or(0) != 0; };
  Hide();
  const bool off = !drm->LastCommitRefused() && !active();
  Show(true);
  // (the depth is asked again, and what goes out now looked at again)
  ResetOutputDepth();
  if (!off)
  {
    CLog::Log(LOGWARNING, "Output depth: turning the output off was refused: 8 bits go out with "
                          "the next change of mode");
    return;
  }
  if (!active())
  {
    CLog::Log(LOGERROR, "Output depth: the output could not be turned on again: it is asked to "
                        "again, after 1 s and then less often");
    drm->AllowModeset();
    OutputLeftOff();
  }
}

namespace
{
// Kodi's channel of a name ("FL", "SL"; AE_CH_NULL for any other)
AEChannel ChannelOfName(const std::string& name)
{
  for (int ch = AE_CH_FL; ch < AE_CH_MAX; ++ch)
    if (name == CAEChannelInfo::GetChName(static_cast<AEChannel>(ch)))
      return static_cast<AEChannel>(ch);
  return AE_CH_NULL;
}

// The channel names of a list in its order ("FL, FR, FC"), Kodi's channels only
std::vector<std::string> ChannelNamesOf(const std::string& list)
{
  std::vector<std::string> names;
  for (const std::string& part : StringUtils::Split(list, ","))
  {
    std::string name = part;
    StringUtils::Trim(name);
    if (ChannelOfName(name) != AE_CH_NULL &&
        std::find(names.begin(), names.end(), name) == names.end())
      names.push_back(name);
  }
  return names;
}
} // namespace

void CWinSystemGbmGLESContext::SpeakerPlanInfo(std::map<std::string, std::string>& info,
                                               const std::string& streamLit,
                                               const std::string& streamChannels,
                                               const std::string& codec,
                                               bool sound) const
{
  namespace SP = KODI::UTILS::SPEAKER_PLAN;
  const std::string& kind = info["hades.audio.path"];
  // (Hades: a video without a stream of sound sends none, though the sink stays open with the
  // silence it is fed: no speaker of the plan gets sound then)
  const SP::Path path = !sound               ? SP::Path::NOT_KNOWN
                        : kind == "bitstream" ? SP::Path::PASSTHROUGH
                        : kind == "pcm"       ? SP::Path::DECODED
                                              : SP::Path::NOT_KNOWN;
  // what Hades sends, where it decodes: the layout that the sink was opened with
  std::vector<std::string> sentNames;
  AEAudioFormat sink;
  IAE* ae = CServiceBroker::GetActiveAE();
  if (path == SP::Path::DECODED && ae && ae->GetCurrentSinkFormat(sink))
    for (unsigned int i = 0; i < sink.m_channelLayout.Count(); ++i)
      sentNames.emplace_back(CAEChannelInfo::GetChName(sink.m_channelLayout[i]));
  SP::Places sent;
  for (const std::string& name : sentNames)
    if (SP::IsKnownChannel(name))
      sent.insert(name);
  sent = SP::Positions(sent);

  // what the display or receiver declares (SpeakerPlan.h, DeclaredBy()): of the sound output that
  // the sink opened or, while the audio engine has not said that one, of the output of the path in
  // use; the EDID of its display where an output of the graphics cards has that display (the one
  // Kodi shows on, or another: an AV receiver on an output of its own), else its ELD. Worked out
  // again with every publication of the page: an ELD that comes later, or changes with a mode, is
  // taken as soon as the audio engine says it.
  SP::SinkFacts facts;
  std::string declaredBy;
  if (path != SP::Path::NOT_KNOWN)
  {
    uint64_t generation = 0;
    const std::vector<KODI::UTILS::SoundOutput> outputs =
        KODI::UTILS::CSoundOutputsInUse::Get(generation);
    const auto withRole = [&outputs](const char* role)
    {
      return std::find_if(outputs.begin(), outputs.end(), [role](const KODI::UTILS::SoundOutput& o)
                          { return o.role.find(role) != std::string::npos; });
    };
    auto output = withRole("the output that the sink opened");
    if (output == outputs.end())
      output = withRole(path == SP::Path::PASSTHROUGH ? "the passthrough output in use"
                                                      : "the audio output in use");
    if (output != outputs.end())
    {
      facts.output = true;
      facts.kind = output->kind == KODI::UTILS::SoundOutput::Kind::DISPLAY
                       ? SP::SinkFacts::Kind::DISPLAY
                   : output->kind == KODI::UTILS::SoundOutput::Kind::OTHER
                       ? SP::SinkFacts::Kind::OTHER
                       : SP::SinkFacts::Kind::UNKNOWN;
      facts.identity = output->identity.Known();
      facts.eld = output->eld;
      const auto display = ShownDisplayInfo();
      if (facts.identity && display &&
          KODI::UTILS::SameDisplay(output->identity, KODI::UTILS::IdentityOfEdid(display->Edid())))
      {
        facts.shown = true;
        facts.edid = display->Edid();
        declaredBy = DisplayModel();
      }
      else if (facts.identity)
      {
        if (m_DRM)
          facts.edid = m_DRM->EdidOfSoundDisplay(output->identity);
        declaredBy = output->identity.model.empty() ? output->identity.MakerLetters()
                                                    : output->identity.model;
      }
    }
  }
  const SP::SinkDeclared declared = SP::DeclaredBy(facts);
  if (declared.places)
  {
    info["hades.audio.declby"] = declaredBy;
    std::string off;
    for (const std::string& name : declared.off)
      off += (off.empty() ? "" : ", ") + name;
    info["hades.audio.declmore"] = off;
    // (Hades: what the layout is, accepted up to, and by which device as far as the EDID's physical
    // address tells: never the name of the display for a repeater's own blocks, never "the TV" where
    // the EDID cannot tell the TV from what is on its eARC; and the speakers it has only where it
    // says them, SpeakerPlan.h DeclarerOf(), RoomPlaces())
    info["hades.audio.declsrc"] = declared.declarer == SP::Declarer::REPEATER ? "repeater"
                                  : declared.declarer == SP::Declarer::DISPLAY_OR_ITS_ARC
                                      ? "orarc"
                                      : "";
    info["hades.audio.declroom"] = declared.room ? SP::LayoutName(*declared.room) : "";
    info["hades.audio.declnoroom"] = declared.room ? "" : "1";
  }
  info["hades.audio.declfrom"] = declared.from == "eld" ? "eld" : "";
  // ... and kodi.log says where they come from, each time that changes
  {
    const std::string address = SP::PhysicalAddressText(declared.audio.physicalAddress);
    const std::string by =
        declared.declarer == SP::Declarer::REPEATER
            ? "the device between this PC and " + declaredBy + " (a repeater: physical address " +
                  address + "; the name is the display's, the sound blocks are its own)"
        : declared.declarer == SP::Declarer::DISPLAY_OR_ITS_ARC
            ? declaredBy + " or the device on its eARC/ARC (physical address " + address +
                  ": the EDID cannot tell which)"
            : declaredBy;
    const std::string said =
        declared.places
            ? StringUtils::Format(
                  "accepts up to {}, declared by {} ({}){}; {}",
                  SP::LayoutName(*declared.places), by,
                  declared.from == "edid"        ? "the EDID of the display shown"
                  : declared.from == "edidother" ? "the EDID of its own output"
                                                 : "its ELD: no heights",
                  declared.off.empty() ? "" : ", and speakers the plan has no place for",
                  declared.room ? "the speakers it says it has (Room Configuration or Speaker "
                                  "Location Data Block): " +
                                      SP::LayoutName(*declared.room)
                                : "no Room Configuration or Speaker Location Data Block: which "
                                  "speakers it has is not said")
            : "none: " + declared.why;
    if (said != m_speakersDeclaredSaid)
    {
      m_speakersDeclaredSaid = said;
      CLog::Log(LOGINFO, "Player information: the speakers that the display or receiver declares: {}",
                said);
    }
  }
  const SP::ObjectStream objects = SP::ObjectStreamOf(codec);
  const SP::Plan plan = SP::PlanOf(path, SP::Positions(SP::Names(streamLit)), sent, declared.places,
                                   objects, SP::ObjectsDeclared(declared.audio, objects));
  info["hades.audio.spk"] = plan.sound;
  info["hades.audio.spkobj"] = plan.objects;
  info["hades.audio.spkdecl"] = plan.declared;
  info["hades.audio.objects"] = plan.objectsSaid;
  info["hades.audio.decl"] = declared.places ? SP::LayoutName(*declared.places) : "";
  info["hades.audio.declwhy"] = declared.places ? "" : declared.why;
  if (path != SP::Path::DECODED || sentNames.empty())
    return;
  // (by its layout: the plan shows where each channel goes)
  info["hades.audio.sent"] = SP::LayoutName(sent);

  // what the downmix folds: the matrix that libswresample builds for the decoder's layout and the
  // sink's, with the levels that Kodi gives it (CActiveAEResampleFFMPEG::Init(): the centre and the
  // surrounds at -3 dB, the LFE at audiooutput.mixsublevel, nothing where it is 0); which input goes
  // into which output does not depend on the levels that are not 0
  const std::vector<std::string> in = ChannelNamesOf(streamChannels);
  bool folds = false;
  for (const std::string& name : in)
    folds |= std::find(sentNames.begin(), sentNames.end(), name) == sentNames.end();
  if (!folds)
    return;
  std::vector<std::string> out;
  uint64_t inMask = 0, outMask = 0;
  for (const std::string& name : in)
    inMask |= CAEUtil::GetAVChannelMask(ChannelOfName(name));
  for (const std::string& name : sentNames)
    if (ChannelOfName(name) != AE_CH_NULL &&
        !(outMask & CAEUtil::GetAVChannelMask(ChannelOfName(name))))
    {
      outMask |= CAEUtil::GetAVChannelMask(ChannelOfName(name));
      out.push_back(name);
    }
  AVChannelLayout inLayout = {}, outLayout = {};
  if (av_channel_layout_from_mask(&inLayout, inMask) < 0 ||
      av_channel_layout_from_mask(&outLayout, outMask) < 0)
    return;
  // (the names in the order of the layouts' channels, as the matrix has them)
  const auto ordered = [](const AVChannelLayout& layout, const std::vector<std::string>& names)
  {
    std::vector<std::string> o;
    for (int i = 0; i < layout.nb_channels; ++i)
    {
      const AVChannel ch = av_channel_layout_channel_from_index(&layout, i);
      for (const std::string& n : names)
        if (CAEUtil::GetAVChannel(ChannelOfName(n)) == ch)
          o.push_back(n);
    }
    return o;
  };
  const std::vector<std::string> inOrdered = ordered(inLayout, in);
  const std::vector<std::string> outOrdered = ordered(outLayout, out);
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  const double lfe =
      settings ? settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_MIXSUBLEVEL) / 100.0 : 0.0;
  // (the whole block that libswresample writes, 64 x 64, whatever the layouts: a matrix of their
  // channels alone was overrun and the heap corrupted, SP::SWR_MATRIX_SIZE)
  const std::size_t inChannels = static_cast<std::size_t>(inLayout.nb_channels);
  std::vector<double> matrix(SP::SWR_MATRIX_SIZE);
  const int built =
      swr_build_matrix2(&inLayout, &outLayout, M_SQRT1_2, M_SQRT1_2, lfe, 1.0, 1.0, matrix.data(),
                        static_cast<ptrdiff_t>(SP::SWR_MATRIX_STRIDE), AV_MATRIX_ENCODING_NONE,
                        nullptr);
  av_channel_layout_uninit(&inLayout);
  av_channel_layout_uninit(&outLayout);
  if (built < 0 || inOrdered.size() != inChannels || outOrdered.size() != out.size() ||
      inChannels > SP::SWR_MATRIX_STRIDE || out.size() > SP::SWR_MATRIX_STRIDE)
    return;
  std::string dropped;
  info["hades.audio.fold"] =
      SP::Folded(inOrdered, outOrdered, matrix, SP::SWR_MATRIX_STRIDE, dropped);
  info["hades.audio.folddrop"] = dropped;
}

// Hades: HDR of more than 8 bits that the parameters of nvidia-modeset made, and whether the display
// locked onto it: its SCDC, read CHECK_AFTER_MS after the commit that put it out (and again after
// the output was turned off and on for a hot-plug event), through the DDC port of the connector, on
// a thread of its own, as LookForRelink() reads it. Not locked: one level less for this mode for the
// rest of the session, written to nvidia-modeset, and the output turned off and on so that NVKMS
// sets it so now (as for a hot-plug event); the log says it. HdrMoreBits.h.
void CWinSystemGbmGLESContext::LookForHdrLock()
{
  using namespace HDR_MORE_BITS;
  if (!m_hdrLockArmed && !m_hdrLockRead.valid())
    return;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  Check check;
  check.made = m_hdrLockArmed ? m_hdrOnOutput : Made::NOTHING;
  check.sinceMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - m_hdrLockAt)
                      .count();
  check.outputOn = connector && drm->IsActive() && drm->GetCrtc() &&
                   drm->GetCrtc()->ReadPropertyValue("ACTIVE").value_or(0) != 0;
#ifdef HAVE_DVBRIDGE
  check.outputOn = check.outputOn && !m_outputHandover.HoldsOutput();
#endif
  // (Hades: also while the outputs are probed after a hot-plug event: LookForDeepLock())
  check.readInFlight = m_relinkRead.valid() || m_relinkProbe.InFlight() || m_hdrLockRead.valid();
  std::string said;
  if (m_hdrLockRead.valid())
  {
    if (m_hdrLockRead.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
      return;
    const HOTPLUG_RELINK::ScdcRead read = m_hdrLockRead.get();
    if (check.made == Made::NOTHING)
      return; // (the output changed while it was read)
    check.readInFlight = false;
    check.lock = LockOf(read.flags, read.config,
                        m_hdrLockLink == HOTPLUG_RELINK::Link::TMDS_SCRAMBLED);
    said = read.said;
  }
  const Step step = Next(check);
  if (step == Step::WAIT)
    return;
  const std::string what = std::string(Name(m_hdrOnOutput));
  const std::string where = m_hdrLockKey;
  if (step == Step::DROP)
  {
    m_hdrLockArmed = false;
    return;
  }
  if (step == Step::READ)
  {
    const int fd = drm->GetFileDescriptor();
    const auto port = connector->SupportsProperty("NV_DDC_I2C_PORT")
                          ? connector->ReadPropertyValue("NV_DDC_I2C_PORT")
                          : std::optional<uint64_t>{};
    const auto outputs = OutputsOfDevice(fd, false);
    const auto own = outputs.find(*connector->GetConnectorId());
    const std::string device = PciDeviceOf(fd);
    std::string why;
    if (!port || *port >= HOTPLUG_RELINK::NO_DDC_PORT)
      why = "nvidia-drm names no DDC port of the connector (NV_DDC_I2C_PORT)";
    else if (own == outputs.end() || own->second.second.empty() || device.empty())
      why = "the EDID of the connector or its graphics card could not be read";
    else
    {
      try
      {
        m_hdrLockRead = std::async(std::launch::async, ReadScdcOf, device,
                                   static_cast<unsigned int>(*port), own->second.second,
                                   m_hdrLockLink);
        return;
      }
      catch (const std::system_error& error)
      {
        why = StringUtils::Format("no thread could be started for it ({})", error.what());
      }
    }
    CLog::Log(LOGINFO,
              "HDR output: whether the display locked onto HDR in {} in {} is not known: its SCDC "
              "could not be read ({}); it stays so",
              what, where, why);
    m_hdrLockArmed = false;
    return;
  }
  if (step == Step::KEEP || step == Step::UNKNOWN)
  {
    CLog::Log(LOGINFO, "HDR output: {} in {} ({}){}", what, where, said,
              step == Step::KEEP ? ": the display locked onto it"
                                 : ": what the display locked onto cannot be told from it; it "
                                   "stays so");
    m_hdrLockArmed = false;
    return;
  }

  // Step::STEP_DOWN
  const Level below = Below(m_hdrOnOutput);
  m_hdrMoreBitsCap[where] = below;
  CLog::Log(LOGWARNING,
            "HDR output: the display did not lock onto HDR in {} in {} ({}): for the rest of the "
            "session this mode goes out with {}, and the output is turned off and on so that the "
            "driver sets it so now (HdrMoreBits.h)",
            what, where, said, Name(below));
  m_hdrLockArmed = false;
  m_hdrOnOutput = Made::NOTHING;
  ApplyHdrMoreBits();
  // As RelinkDecide() does: the display's answer to it is taken as an echo of it
  m_relinkDone = true;
  m_relinkAt = std::chrono::steady_clock::now();
  const auto active = [&drm]
  { return drm->GetCrtc() && drm->GetCrtc()->ReadPropertyValue("ACTIVE").value_or(0) != 0; };
  Hide();
  const bool off = !drm->LastCommitRefused() && !active();
  Show(true);
  // (the depth is asked again, and what goes out now looked at again)
  ResetOutputDepth();
  if (!off)
  {
    CLog::Log(LOGWARNING,
              "HDR output: turning the output off was refused: {} goes out with the next change of "
              "mode",
              Name(below));
    return;
  }
  if (!active())
  {
    CLog::Log(LOGERROR, "HDR output: the output could not be turned on again: it is asked to "
                        "again, after 1 s and then less often");
    drm->AllowModeset();
    OutputLeftOff();
  }
}

// Hades: underscanned in the AVI InfoFrame of every picture, as videoscreen.hadesaviunderscan says
// (AviUnderscan.h): nvidia-modeset.hades_avi_underscan written LOOK_AFTER_MS after the first frame
// of Kodi's start (the module starts with it off at each boot) and after the first frame after each
// change of the setting. It counts from the next mode set of the head: where the output is on,
// drives an HDMI display and no Dolby Vision goes out, the output is turned off and on so that it
// goes out now, as LookForHdrLock() does; Dolby Vision says underscanned either way.
void CWinSystemGbmGLESContext::LookForAviUnderscan()
{
  if (!m_aviUnderscanLook.load())
    return;
  const auto now = std::chrono::steady_clock::now();
  if (!m_aviUnderscanSince)
  {
    m_aviUnderscanSince = now;
    return;
  }
  if (now - *m_aviUnderscanSince < std::chrono::milliseconds(AVI_UNDERSCAN::LOOK_AFTER_MS))
    return;
  m_aviUnderscanSince.reset();
  m_aviUnderscanLook = false;
  const std::optional<bool> parameter = AVI_UNDERSCAN::Read();
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!parameter || !settings)
    return; // (no such parameter: not NVIDIA's driver with the modules of Hades)
  const bool wanted = settings->GetBool(AVI_UNDERSCAN::SETTING);
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  const auto active = [&drm]
  { return drm->GetCrtc() && drm->GetCrtc()->ReadPropertyValue("ACTIVE").value_or(0) != 0; };
  const bool outputOn = connector && drm->IsActive() && active();
  const bool hdmi =
      connector && NVIDIA_DUAL_MODE::DrivenAsHdmi(
                       connector->GetType(),
                       connector->SupportsProperty(NVIDIA_DUAL_MODE::PROPERTY)
                           ? connector->ReadPropertyValue(NVIDIA_DUAL_MODE::PROPERTY)
                           : std::nullopt);
  bool dolbyVision = false;
#ifdef HAVE_DVBRIDGE
  dolbyVision = m_outputHandover.HoldsOutput() || m_dvMenus;
#endif
  const char* with = wanted ? "with every picture" : "with Dolby Vision only";
  const AVI_UNDERSCAN::Act act =
      AVI_UNDERSCAN::Decide(parameter, wanted, outputOn, hdmi, dolbyVision);
  if (act == AVI_UNDERSCAN::Act::NOTHING)
  {
    CLog::Log(LOGINFO,
              "Output: the AVI InfoFrame says underscanned {} (videoscreen.hadesaviunderscan, "
              "{})",
              with, AVI_UNDERSCAN::PARAMETER);
    return;
  }
  if (!AVI_UNDERSCAN::Write(wanted))
  {
    CLog::Log(LOGWARNING, "Output: {} could not be set to {}: the AVI InfoFrame stays as it was",
              AVI_UNDERSCAN::PARAMETER, wanted ? "Y" : "N");
    return;
  }
  if (act == AVI_UNDERSCAN::Act::WRITE)
  {
    CLog::Log(LOGINFO,
              "Output: the AVI InfoFrame says underscanned {} (videoscreen.hadesaviunderscan): {} set "
              "to {}; {}",
              with, AVI_UNDERSCAN::PARAMETER, wanted ? "Y" : "N",
              !outputOn ? "it goes out when the output is on again"
              : !hdmi   ? "the output drives no HDMI display now"
                        : "Dolby Vision says underscanned either way, and its end sends it");
    return;
  }
  // Act::WRITE_AND_SET_AGAIN, as LookForHdrLock() does: the display's answer to it is taken as an
  // echo of it
  CLog::Log(LOGINFO,
            "Output: the AVI InfoFrame says underscanned {} (videoscreen.hadesaviunderscan): {} set "
            "to {}, and the output is turned off and on so that the driver sends it now",
            with, AVI_UNDERSCAN::PARAMETER, wanted ? "Y" : "N");
  m_relinkDone = true;
  m_relinkAt = now;
  Hide();
  const bool off = !drm->LastCommitRefused() && !active();
  Show(true);
  // (what goes out now is looked at again)
  ResetOutputDepth();
  if (!off)
  {
    CLog::Log(LOGWARNING, "Output: turning the output off was refused: the AVI InfoFrame goes out "
                          "with the next change of mode");
    return;
  }
  if (!active())
  {
    CLog::Log(LOGERROR, "Output: the output could not be turned on again: it is asked to again, "
                        "after 1 s and then less often");
    drm->AllowModeset();
    OutputLeftOff();
  }
}

bool CWinSystemGbmGLESContext::SetGuiCompositing(int colorTransfer)
{
#ifdef HAVE_DVBRIDGE
  // Hades: the menus in Dolby Vision draw their GUI the composed way: the renderer of a video that ends
  // and hands the output back to them turns it off (its teardown), and they keep it
  if (m_dvMenus && colorTransfer == 0)
    return m_guiCompositing;
  // Hades: ... and so do the menus in HDR10 (CHdr10Menus): nothing turns it off while they go out but their
  // end (Hdr10MenusEnd()); and the renderer of a video that went out in HDR10 and ends gives the output back to
  // them where they may take it (Hdr10MenusAfterVideo(); its SetHDR() without a picture, which follows, sets
  // theirs)
  if (colorTransfer == 0 && (m_hdr10Menus || Hdr10MenusAfterVideo()))
    return m_guiCompositing;
#endif
  m_guiCompositing = (colorTransfer != 0);
  // (Hades: told again below where the composite is set up into SDR of BT.2020)
  m_compositeSdrWide = false;
  m_compositeEyesTold = false;

  if (m_guiCompositing)
  {
    if (!m_compositeShader)
    {
      std::string defines;
      m_compositeCodeBits = CompositeCodeBits();
      if (m_compositeCodeBits)
        defines += KODI::UTILS::LIMITED_RANGE::Defines(m_compositeCodeBits);
      m_compositeShader = std::make_unique<CGuiCompositeShaderGLES>(defines);
      ++m_compositeRevision;
      if (!m_compositeShader->CompileAndLink())
      {
        CLog::Log(LOGERROR, "CWinSystemGbmGLESContext: failed to compile GUI composite shader");
        m_compositeShader.reset();
        m_guiCompositing = false;
        return false;
      }
    }

    m_compositeTransfer = colorTransfer;
    m_compositeWhiteFailed = 0;
    m_compositeGammaFailed = -1.0f;
    ++m_compositeRevision;
    if (!m_compositeShader->CreateLUTs(colorTransfer, GuiWhiteForOutput(), GuiToneGamma()))
    {
      CLog::Log(LOGERROR, "CWinSystemGbmGLESContext: failed to create LUTs");
      m_compositeShader.reset();
      m_guiCompositing = false;
      return false;
    }
    // (Hades: SDR in a wide container, BT.2020 or DCI-P3, as the composite's tables were made: it
    // was BT.2020 alone, and with DCI-P3 Kodi took the composite for one of HDR (PQ graphics went
    // over SDR unconverted), its renderer ended SDR in the container and could not turn the
    // composite off, and native Dolby Vision kept it)
    m_compositeSdrWide = m_compositeShader->IsSdrWide();
    // (Hades: what the GUI goes out as is told for PQ and HLG; into SDR of a wide container the line
    // of SDR in that container says it, and what was told is forgotten, so that the next HDR
    // composite is told again)
    if (m_compositeSdrWide)
      m_compositeToldPQ = -1;
    else
      TellGuiComposite();
  }
  else
  {
    m_guiFbo.Cleanup();
    m_guiFboWidth = 0;
    m_guiFboHeight = 0;
    m_guiFboAttachDepth = false;
    m_compositeShader.reset();
    if (m_guiMask)
    {
      dvbridge_guimask_destroy(m_guiMask);
      m_guiMask = nullptr;
      m_hdrMaskPending = false;
    }
    if (m_coverMask)
    {
      dvbridge_guimask_destroy(m_coverMask);
      m_coverMask = nullptr;
      m_coverPending = false;
      m_coverKnown = false;
    }
    m_dvGuiReuse.Restart();
    m_guiSeen = false;
    m_guiReusing = false;
  }

  return m_guiCompositing;
}

int CWinSystemGbmGLESContext::CompositeCodeBits()
{
#ifdef HAVE_DVBRIDGE
  if (m_outputHandover.HoldsOutput())
    return 0;
#endif
  return UseLimitedColor() ? GetOutputCodeBits() : 0;
}

int CWinSystemGbmGLESContext::GetOutputCodeBits() const
{
  const int bits = GetOutputBitDepth();
#ifdef HAVE_DVBRIDGE
  // (half floats go out at the depth of the link: the one that nvidia-drm said with HDR on)
  if (const int link = static_cast<int>(m_outNvidiaBpc.load()); link && HasFloatOutput())
    return link;
#endif
  return KODI::UTILS::LIMITED_RANGE::CodeBits(bits);
}

KODI::UTILS::SDRWIDE::Facts CWinSystemGbmGLESContext::SdrWideFacts(bool mapped, int container) const
{
  namespace SDRWIDE = KODI::UTILS::SDRWIDE;
  SDRWIDE::Facts f;
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  f.mapped = mapped;
  if (mapped)
  {
    // (Hades: an HDR picture mapped to SDR, in the container asked for: videoscreen.hadessdrhdrgamut)
    f.container = static_cast<SDRWIDE::Container>(container);
    f.setting = f.container != SDRWIDE::Container::BT709;
  }
  else
    f.setting = settings && settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESSDRBT2020);
  const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
  f.test = advanced && advanced->m_videoSdrBt2020Test;
  f.display = DisplayDeclaresBt2020Rgb();
  f.driver = ConnectorOffersBt2020Rgb();
  f.displayP3 = DisplayDeclaresP3Rgb();
  f.driverP3 = ConnectorOffersP3Rgb();
#ifdef HAVE_DVBRIDGE
  f.nativeDV = m_outputHandover.HoldsOutput() || m_dvMenus;
#endif
  // (Hades: a 3D output that puts both eyes into one picture: anaglyph, interlaced, checkerboard. The eyes of a 3D
  // output split side by side or one above the other, and 2D of a 3D video, are drawn into BT.2020 or DCI-P3 as a
  // 2D picture is: the composite of the GUI covers the whole frame, and each eye has its own view, WholeBuffer.h)
  f.stereo = KODI::UTILS::STEREO3D::MixesEyes(
      const_cast<CWinSystemGbmGLESContext*>(this)->GetGfxContext().GetStereoMode());
  return f;
}

int CWinSystemGbmGLESContext::SdrMappedContainer(std::string* why, bool stereo) const
{
  namespace SDRWIDE = KODI::UTILS::SDRWIDE;
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  const int setting =
      settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESSDRHDRGAMUT)
          ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESSDRHDRGAMUT)
          : 0;
  // (Hades: a picture of a 3D video, in the gamut that the choice for 3D video asks for, where it asks for one:
  // KODI::UTILS::STEREO3D::Container())
  const SDRWIDE::Container asked = SDRWIDE::ContainerOfSetting(
      stereo ? KODI::UTILS::STEREO3D::Container(Stereo3DChoice(), setting) : setting);
  if (asked == SDRWIDE::Container::BT709)
    return 0;
  const SDRWIDE::Why w = SDRWIDE::Check(SdrWideFacts(true, static_cast<int>(asked)));
  if (w == SDRWIDE::Why::NONE)
    return static_cast<int>(asked);
  if (why)
    *why = StringUtils::Format("{} was asked for, and {}", SDRWIDE::ContainerName(asked),
                               SDRWIDE::Text(w, true));
  return 0;
}

int CWinSystemGbmGLESContext::SdrVideoContainer(std::string* why) const
{
  // Hades: an SDR video in the container that videoscreen.hadessdrgamut asks for (KODI::UTILS::SDRWIDE): checked as
  // that of an HDR picture mapped to SDR is, with the same facts (the display, the driver, native Dolby Vision, a 3D
  // mode that puts both eyes into one picture)
  namespace SDRWIDE = KODI::UTILS::SDRWIDE;
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  const SDRWIDE::Container asked = SDRWIDE::PlainContainerOfSetting(
      settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESSDRGAMUT)
          ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESSDRGAMUT)
          : 0);
  if (asked == SDRWIDE::Container::BT709)
    return 0;
  const SDRWIDE::Why w = SDRWIDE::Check(SdrWideFacts(true, static_cast<int>(asked)));
  if (w == SDRWIDE::Why::NONE)
    return static_cast<int>(asked);
  if (why)
    *why = StringUtils::Format("{} was asked for (videoscreen.hadessdrgamut), and {}",
                               SDRWIDE::ContainerName(asked), SDRWIDE::Text(w, true));
  return 0;
}

std::string CWinSystemGbmGLESContext::SetSdrWide(const VideoPicture* picture,
                                                 int container,
                                                 bool mapped)
{
  namespace SDRWIDE = KODI::UTILS::SDRWIDE;
  if (!picture)
  {
    if (m_guiCompositing && m_compositeSdrWide)
      SetGuiCompositing(0);
    // (Hades: and the display is no longer told SDR by an HDR InfoFrame: SetSdrSignal())
    SetSdrSignal(false);
    return {};
  }

  // (Hades: an SDR video of BT.2020 goes out in BT.2020; an HDR picture mapped to SDR in the container asked for)
  const SDRWIDE::Facts f = SdrWideFacts(mapped, mapped ? container : 1);
  const bool p3 = f.container == SDRWIDE::Container::P3_D65;
  const char* const name = SDRWIDE::ContainerName(f.container);

  const SDRWIDE::Why why = SDRWIDE::Check(f);
  if (why != SDRWIDE::Why::NONE)
    return SDRWIDE::Text(why, mapped);
  if (!SetGuiCompositing(p3 ? CGuiCompositeShaderGLES::SDR_P3_D65
                            : CGuiCompositeShaderGLES::SDR_BT2020))
    return StringUtils::Format("the GUI composite into {} could not be set up (the line of the log "
                               "before says why)",
                               name);
  // the display is told BT.2020 (GetColorimetry(): BT2020_YCC, sent as BT2020_RGB: Kodi scans out
  // RGB), where the driver can tell it (a test may go on without) (Hades: or DCI-P3 RGB (D65))
  if (p3 ? f.driverP3 : f.driver)
  {
    if (p3)
      SetColorimetryP3D65();
    else
    {
      VideoPicture told{};
      told.color_space = AVCOL_SPC_BT2020_NCL;
      told.iWidth = picture->iWidth;
      told.iHeight = picture->iHeight;
      SetColorimetry(&told);
    }
    // ... and SDR, where an HDR10 picture before it may have left the display in PQ at the same
    // gamut (SetSdrSignal())
    SetSdrSignal(true);
  }
  if (f.test)
    CLog::Log(LOGWARNING,
              "SDR in {}: for a test (advancedsettings.xml <video><sdrbt2020test>): the "
              "display ({}) and the driver ({}) were not asked{}",
              name, (p3 ? f.displayP3 : f.display) ? "declares it" : "does not declare it",
              (p3 ? f.driverP3 : f.driver) ? "offers it" : "does not offer it",
              (p3 ? f.driverP3 : f.driver) ? "" : ", and the display is told nothing");
  return {};
}

void CWinSystemGbmGLESContext::TellGuiComposite()
{
  if (!m_compositeShader)
    return;
  const int pq = m_compositeShader->IsPQ() ? 1 : 0;
  const int white = m_compositeShader->GetReferenceWhite();
  const float gamma = m_compositeShader->GetGamma();
  if (pq == m_compositeToldPQ && white == m_compositeToldWhite && gamma == m_compositeToldGamma)
    return;
  m_compositeToldPQ = pq;
  m_compositeToldWhite = white;
  m_compositeToldGamma = gamma;
  // Hades: (below the setting: within the display's peak in Low-Latency, GuiWhiteForOutput())
  const int asked = GuiReferenceWhite();
  CLog::Log(LOGINFO,
            "CWinSystemGbmGLESContext: the GUI goes out in {} with its white at {:.0f} cd/m2 "
            "({}% of the reference white of ITU-R BT.2408) and the tone curve {} "
            "(videoscreen.hadesguiwhite, videoscreen.hadesguicurve){}",
            pq ? "PQ" : "HLG", 2.03 * white, white, CGuiCompositeShaderGLES::CurveName(gamma),
            white < asked && m_dvBridge && m_dvBridge->LowLatency()
                ? StringUtils::Format(": the setting asks for {:.0f} cd/m2, above the peak of the "
                                      "display's Dolby Vision Low-Latency target ({:.0f} cd/m2), "
                                      "which shows the picture as it is sent; the whole GUI is "
                                      "scaled to it",
                                      2.03 * asked, m_dvBridge->LowLatencyPeak())
                : std::string());
}

int CWinSystemGbmGLESContext::GuiWhiteForOutput() const
{
  const int white = GuiReferenceWhite();
  if (!m_dvBridge || !m_dvBridge->LowLatency() || !m_outputHandover.HeldLowLatency())
    return white;
  return CDVMenus::LowLatencyWhite(white, m_dvBridge->LowLatencyPeak());
}

bool CWinSystemGbmGLESContext::BeginGuiComposite(bool guiWillRender)
{
#ifdef HAVE_DVBRIDGE
  // Hades: the menus in Dolby Vision start, go on or end, before the GUI of this frame is drawn
  if (m_sdrMenus)
    SdrMenusCheck();
  DVMenusUpdate();
  // Hades: ... and then the menus in HDR10, which give way to them (CHdr10Menus)
  Hdr10MenusUpdate();
  // Hades: ... and an SDR video sent in HDR10 (CSdrAsHdr10)
  if (m_sdrAsHdr10)
    SdrAsHdr10Update();
#endif
  m_guiBackDrawn = false; // (Hades: EndGuiComposite())
  m_guiFboDrawing = false; // (Hades: CaptureStateBlock())
  // (Hades: the pass 7 mask of this frame is asked for by its picture, DVTilesUpdate(): what a
  // frame before asked says nothing of this one, of HDR over the tunnel or of another video)
  m_packerTried = false;
  // Hades: until the composite of this frame's GUI pass is set up, below (GuiPassUncomposited())
  m_guiPassUncomposited = guiWillRender;
  if (!m_guiCompositing)
    return false;
  const auto failed = [this]()
  {
#ifdef HAVE_DVBRIDGE
    SdrMenusEnd(true);
#endif
    return false;
  };

  // Hades: the range is a define of the composite shader (KODI_LIMITED_RANGE), set when the shader
  // is made: made again where who compresses the range changed since (the colour range, once the
  // kernel has it: CRgbRange; native Dolby Vision that holds the output or gives it back), as
  // Kodi's b4fd1ce does, or the depth of its codes. A skipped GUI walk would leave the GUI plane in
  // the old range.
  if (m_compositeShader && m_compositeCodeBits != CompositeCodeBits())
  {
    m_compositeShader.reset();
    if (!SetGuiCompositing(m_compositeTransfer))
      return failed();
    if (!guiWillRender)
      if (CGUIComponent* gui = CServiceBroker::GetGUI())
        gui->GetWindowManager().MarkDirty();
  }

  // A change of the GUI white setting applies from this frame. LUTs that cannot be created leave
  // the ones in use, and that value is not tried again until the setting changes.
  // (Hades: and so a change of its tone curve, videoscreen.hadesguicurve)
  // (Hades: not into SDR of BT.2020, whose GUI white is the code of white)
  if (m_compositeShader && !m_compositeSdrWide)
  {
    const int white = GuiWhiteForOutput();
    const float gamma = GuiToneGamma();
    if (white == m_compositeShader->GetReferenceWhite() && gamma == m_compositeShader->GetGamma())
    {
      // back to the values in use: a failed one is tried again later
      m_compositeWhiteFailed = 0;
      m_compositeGammaFailed = -1.0f;
    }
    else if (white != m_compositeWhiteFailed || gamma != m_compositeGammaFailed)
    {
      ++m_compositeRevision;
      if (m_compositeShader->CreateLUTs(m_compositeTransfer, white, gamma))
      {
        m_compositeWhiteFailed = 0;
        m_compositeGammaFailed = -1.0f;
        TellGuiComposite();
      }
      else
      {
        m_compositeWhiteFailed = white;
        m_compositeGammaFailed = gamma;
        CLog::Log(LOGERROR,
                  "CWinSystemGbmGLESContext: GUI white in HDR {}% with the tone curve {} "
                  "could not be applied, the previous ones stay",
                  white, CGuiCompositeShaderGLES::CurveName(gamma));
      }
    }
  }

  m_guiWillRender = guiWillRender;
  m_guiReusing = false;
  // Hades: a GUI that is drawn is another content of the FBO, and the tile mask of the one before
  // does not tell where it can reach
  if (guiWillRender)
    ++m_guiGen;
  int width = m_nWidth;
  int height = m_nHeight;

  // create or recreate FBO if size or attachments changed
  const bool attachDepth = GetEnabledFrontToBackRendering();
  if (!m_guiFbo.IsValid() || m_guiFboWidth != width || m_guiFboHeight != height ||
      m_guiFboAttachDepth != attachDepth)
  {
    m_guiFbo.Cleanup();
    m_guiFboAttachDepth = false;

    if (!m_guiFbo.Initialize())
    {
      CLog::Log(LOGERROR, "CWinSystemGbmGLESContext: failed to initialize GUI FBO");
      return failed();
    }

    if (!m_guiFbo.CreateAndBindToTexture(GL_TEXTURE_2D, width, height, GL_RGBA))
    {
      CLog::Log(LOGERROR, "CWinSystemGbmGLESContext: failed to create GUI FBO texture {}x{}", width,
                height);
      m_guiFbo.Cleanup();
      return failed();
    }

    if (attachDepth && !m_guiFbo.AttachDepthBuffer(width, height))
    {
      CLog::Log(LOGERROR,
                "CWinSystemGbmGLESContext: failed to attach depth buffer to GUI FBO {}x{}", width,
                height);
      m_guiFbo.Cleanup();
      return failed();
    }

    m_guiFboWidth = width;
    m_guiFboHeight = height;
    m_guiFboAttachDepth = attachDepth;
    m_guiFboClean = false; // fresh FBO is undefined, force a clear
    m_guiSeen = false;
    ++m_guiGen;
    m_tilesUse = false;
    if (!guiWillRender)
    {
      // Hades: made after the pass was left out (a change of size between the decision and
      // here): it holds nothing, and the next frame draws the GUI (never what the memory of the
      // GPU had)
      if (m_guiFbo.BeginRender())
      {
        // (Hades: all of it, the right eye of a 3D output too: ClearWhole())
        ClearWhole(width, height, 0.0f, 0.0f, 0.0f, 0.0f);
        m_guiFbo.EndRender();
        m_guiFboClean = true;
      }
      CServiceBroker::GetGUI()->GetWindowManager().MarkDirty();
    }
    CLog::Log(LOGDEBUG, "CWinSystemGbmGLESContext: created GUI FBO {}x{}", width, height);
  }

#ifdef HAVE_DVBRIDGE
  // Hades: ... which, where nothing is dirty, is what the FBO of the frame before holds
  if (!guiWillRender)
  {
    m_guiReusing = GuiPassReusable();
    if (m_guiReusing)
      m_dvGuiReuse.Skipped();
  }
  DVGuiReuseTell();
  // Hades: the HDR composite (not native output) is told in a line of its own
  if (!m_outputHandover.HoldsOutput())
  {
    m_dvGuiReuse.HdrFrame(m_guiReusing);
    const auto now = std::chrono::steady_clock::now();
    if (m_guiHdrLogAt == std::chrono::steady_clock::time_point{})
      m_guiHdrLogAt = now;
    else if (now - m_guiHdrLogAt >= std::chrono::seconds(10))
    {
      m_guiHdrLogAt = now;
      if (const std::string line = m_dvGuiReuse.HdrLine(
              !m_compositeSdrWide                                              ? "HDR GUI"
              : m_compositeShader && m_compositeShader->GetSdrContainer() == 2 ? "SDR DCI-P3 GUI"
                                                                               : "SDR BT.2020 GUI");
          !line.empty())
        CLog::Log(LOGINFO, "{}", line);
    }
  }
  else
    m_guiHdrLogAt = {};
#endif
  // When GUI render is being skipped, leave the FBO bind/clear out: nothing
  // will draw into it this frame. The FBO's prior sRGB GUI content is
  // implicitly preserved across the skipped frame as a side effect.
  //! @todo The preserved sRGB FBO is currently not leveraged: D2P reuses the
  //! post-PQ GUI plane back buffer directly via display HW, and single-plane
  //! never reaches !guiWillRender (the dirty-driven skip is gated on
  //! IsRenderingVideoLayer). Future single-plane "gate, don't move" work
  //! lets the GUI walk skip while CompositeGui still runs each video frame,
  //! re-using this cached sRGB FBO as the composite source.
  if (!guiWillRender)
    return true;

  if (!m_guiFbo.BeginRender())
    return failed();
  // Hades: the GUI of this frame goes into the FBO from here (what an add-on draws: CaptureStateBlock())
  m_guiFboDrawing = true;

  // Clear only when the FBO holds stale content; idle frames are already clean.
  // (Hades: all of it, whatever viewport and scissor box the frame before left: in a 3D output
  // those of the left eye's place, and the right eye of the FBO was never cleared: ClearWhole())
  if (!m_guiFboClean)
  {
    ClearWhole(width, height, 0.0f, 0.0f, 0.0f, 0.0f);
    m_guiFboClean = true;
  }

#ifdef HAVE_DVBRIDGE
  // Hades: (the GUI of this frame goes into the FBO, from which a frame of the menus is made)
  m_dvMenusTarget = m_dvMenus;
#endif
  m_guiPassUncomposited = false;
  return true;
}

bool CWinSystemGbmGLESContext::GuiPassUncomposited() const
{
#ifdef HAVE_DVBRIDGE
  // (Hades: native output draws the picture into a frame of its own, not into the window's buffer)
  if (m_outputHandover.HoldsOutput())
    return false;
#endif
  return m_guiPassUncomposited;
}

void CWinSystemGbmGLESContext::CaptureStateBlock()
{
  CRenderSystemGLES::CaptureStateBlock();
  // Hades: an add-on that draws while the GUI pass draws into the FBO of the composite: the FBO under its
  // viewport put where it may draw instead (KODI::WINDOWING::GBM::CAddonDraw)
  m_addonDraw.Begin(m_guiFboDrawing, KODI::RENDERING::OutputFramebuffer(), m_nWidth, m_nHeight);
}

void CWinSystemGbmGLESContext::ApplyStateBlock()
{
  // Hades: ... and what it drew into the window's framebuffer carried into the FBO, the framebuffers of
  // the GUI pass bound again, before the scissor test is turned on again (it would cut the copy); and a
  // frame in which an add-on drew has a GUI to composite, whatever else is drawn (CompositeGui())
  using Done = KODI::WINDOWING::GBM::CAddonDraw::Done;
  const Done done =
      m_addonDraw.End(m_guiFboDrawing, KODI::RENDERING::OutputFramebuffer(), m_nWidth, m_nHeight);
  if (done != Done::NONE)
    ++m_GUIElementCount;
  if (done == Done::CARRIED && !std::exchange(m_addonCarriedTold, true))
    CLog::Log(LOGINFO, "CWinSystemGbmGLESContext: an add-on draws into the window's framebuffer while "
                       "the GUI is composited (HDR, or the menus in Dolby Vision): what it draws is "
                       "carried into the GUI");
  CRenderSystemGLES::ApplyStateBlock();
}

void CWinSystemGbmGLESContext::EndGuiComposite()
{
  m_guiFboDrawing = false; // (Hades: CaptureStateBlock())
  // Hades: what the GUI pass drew into the FBO, before RenderEx() draws onto the window's buffer
  // (CompositeGui())
  m_guiPassElements = m_guiWillRender ? GetGUIElementCount() : 0;
  if (m_guiWillRender)
    m_guiFbo.EndRender();

  // When the GUI render is skipped this frame, Flip(hasRendered=false, ...)
  // will skip eglSwapBuffers and the back-buffer contents never reach the
  // screen. Clearing it is pure waste. Gate on D2P because single-plane
  // never reaches !m_guiWillRender (the dirty-driven skip is gated on
  // IsRenderingVideoLayer()), so this is the only path that triggers.
  const bool isD2P = m_DRM && m_DRM->GetVideoPlane() != nullptr && m_DRM->GetGuiPlane() != nullptr;
  if (isD2P && !m_guiWillRender)
    return;
  // Hades: single-plane does reach !m_guiWillRender now, where the GUI is composited and no
  // control is dirty (CDVGuiReuse): the picture and the GUI from its FBO go into this buffer all
  // the same, a whole frame that PresentRender() swaps (CDVGuiReuse::Presents())
  m_guiBackDrawn = !m_guiWillRender;

  // Clear the backbuffer before video renders. In the FBO compositing path,
  // video renders in the RenderEx pass with clear=false, so DrawBlackBars is
  // never called. Without this clear, letterbox areas retain stale content
  // from the swap chain when the display resolution doesn't change between
  // GUI and video playback.
  // (Hades: in limited range, the black of that range on a single plane, for PQ, HLG and SDR of
  // BT.2020 alike: KODI::RENDERING::GLES::GuiCompositeClearBlack())
  const float black = KODI::RENDERING::GLES::GuiCompositeClearBlack(m_compositeCodeBits, isD2P);
  // (Hades: the whole buffer: in a 3D output the passes of the eyes leave the viewport and the
  // scissor box of the left eye's place, and the right eye kept what the buffer had where its video
  // draws nothing, its black bars: CWholeBuffer)
  const CWholeBuffer whole(m_nWidth, m_nHeight);
  glClearColor(black, black, black, 0.0f);
  glClear(GL_COLOR_BUFFER_BIT);
}

// CompositeGui is the last GL operation in the frame (called just before EndRender).
// GL state (blend mode, active texture, vertex arrays) is not restored afterward;
// the next frame's rendering sets its own state.
void CWinSystemGbmGLESContext::CompositeGui()
{
  // Hades: whether the picture's pass ran in this frame is what the next frame may rely on
  m_guiVideoLast = m_guiVideoNow;
  m_guiVideoNow = false;

  if (!m_guiFbo.IsValid() || !m_guiFbo.IsBound() || !m_compositeShader)
    return;

  // Only update m_guiFboClean when GUI render fired this frame; otherwise the
  // FBO is in the same state as the previous frame and the flag stays as-is.
  // m_guiFboClean meaning depends on context:
  //   single-plane: "FBO is empty/clean" (no composite work needed)
  //   D2P:          "FBO is empty/clean AND back buffer cache is invalid"
  if (m_guiWillRender)
  {
    // Hades: the elements of the GUI pass, which is what the FBO holds (EndGuiComposite()), not
    // those of the whole frame: a bitmap subtitle of an HDR video is drawn by RenderEx() onto the
    // window's buffer and counted as well, so that a subtitle on screen had the FBO, empty, cleared
    // and composited over the whole window in every frame
    const bool guiEmpty = (m_guiPassElements == 0);
    m_guiFboClean = guiEmpty;
    m_guiSeen = true; // (Hades: the FBO holds what this frame drew, and says if it is empty)
    if (guiEmpty)
      return;
  }
  else if (m_guiFboClean)
  {
    return;
  }

  // D2P with no new render: the cached PQ frame is already in the GUI plane
  // back buffer from the prior composite. Skip the shader pass entirely; Flip
  // will skip eglSwapBuffers too (hasRendered==false because Render was not
  // called), and the display HW keeps scanning out the cached frame while the
  // video plane updates independently via atomic commit.
  if (!m_guiWillRender && m_DRM && m_DRM->GetVideoPlane() != nullptr &&
      m_DRM->GetGuiPlane() != nullptr)
    return;

#ifdef HAVE_DVBRIDGE
  GLint previousFramebuffer = 0;
  GLint previousViewport[4]{};
  GLboolean previousScissor = GL_FALSE;
  const bool dvComposite = m_outputHandover.HoldsOutput();
  if (dvComposite)
  {
    // Hades: a frame of the menus in Dolby Vision: the black picture that the GUI is drawn into
    if (m_dvMenus && !m_dvFrame)
      DVMenusPrepare();
    if (!m_dvFrame || !m_dvBridge)
      return;
    const auto target = m_dvBridge->GetPQFramebuffer();
    if (!target)
    {
      // The frame cannot carry the GUI: it is not presented, and it counts as not shown so that
      // a persistent failure ends in the ordinary output instead of a frozen picture.
      // (Hades: said once a native output: such frames were counted without a word, and two seconds
      // of them end native output with nothing else in the log)
      if (!std::exchange(m_dvGuiTargetSaid, true))
        CLog::Log(LOGWARNING, "DVBridge: a frame could not take the GUI over its picture (the "
                              "picture of the frame has no framebuffer to draw into): it is not "
                              "shown");
      m_dvFrame = false;
      DVBridgeFrameShown(false, m_dvFramePts, m_tunnelSerial);
      return;
    }
    // Hades: the packer composites the GUI itself, from this texture (RenderDVBridge(),
    // SetDrawnOver()): nothing is drawn into the picture, and the frame has something drawn over it
    if (m_dvBridge->GuiInPlace())
    {
      m_dvDrawnOver = true;
      m_dvGuiOver = true;
      m_dvStats.guiInPlace++;
      // Hades: (Low-Latency: the packer of the converted transport, RenderDVBridge())
      if (m_dvBridge->LowLatency())
      {
        if (!m_dvGuiInPlaceLowLatencySaid)
        {
          m_dvGuiInPlaceLowLatencySaid = true;
          CLog::Log(LOGINFO,
                    "DVBridge: Low-Latency: the GUI over the picture is composited by the packer "
                    "of the transport as it packs, from the GUI texture, with the arithmetic of "
                    "the GUI composite: not into the 3840x2160 picture in 32-bit floats, which the "
                    "composite read and wrote and the next frame cleared again where the GUI was "
                    "over its bars (the same bytes, measured on the software bridge; "
                    "video/dvguiinplace)");
        }
      }
      // Hades: (standard Dolby Vision, a frame that goes out converted: the packer of the converted
      // transport, RenderDVBridge())
      else if (!m_dvBridge->SourceTransport())
      {
        if (!m_dvGuiInPlaceStandardSaid)
        {
          m_dvGuiInPlaceStandardSaid = true;
          CLog::Log(LOGINFO,
                    "DVBridge: the GUI over a picture that goes out converted is composited by the "
                    "packer of the transport as it packs, from the GUI texture, with the arithmetic "
                    "of the GUI composite: not into the 3840x2160 picture in 32-bit floats, which "
                    "the composite read and wrote and the next frame cleared again where the GUI "
                    "was over its bars; the level 5 block measured from the GUI texture (the same "
                    "bytes wherever the GUI covers nothing, measured on the software bridge; "
                    "video/dvguiinplace)");
        }
      }
      else if (!m_dvGuiInPlaceSaid)
      {
        m_dvGuiInPlaceSaid = true;
        CLog::Log(LOGINFO,
                  "DVBridge: the GUI over the picture is composited by the packer of the transport, "
                  "from the GUI texture, with the arithmetic of the GUI composite: not into the "
                  "3840x2160 picture in 32-bit floats that it was composited into and the packer "
                  "read again (pictures in YCbCr; the same bytes, measured on the software bridge; "
                  "video/dvguiinplace)");
      }
      return;
    }
    HADES_SCOPES::DrawnOver();
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer);
    glGetIntegerv(GL_VIEWPORT, previousViewport);
    // The GUI covers the whole picture, black bars included, whatever scissor rectangle is set.
    previousScissor = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_FRAMEBUFFER, target);
    glViewport(0, 0, m_dvRaster.width, m_dvRaster.height);
    // Hades: the GUI goes over the bars too: they are cleared again before the next picture
    m_dvBridge->PQTextureDrawn();
  }
  // Hades: the HDR10/HLG composite draws the GUI over the picture in this frame (the 10 s line)
  if (!dvComposite)
    m_dvGuiReuse.HdrDrawn();
#endif

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, m_guiFbo.Texture());

  glEnable(GL_BLEND);

  // In D2P, the GUI plane is composited against a separate video plane by
  // the display HW. The default glBlendFunc also blends the alpha channel,
  // leaving the GUI plane buffer with src.a^2; the hardware composite then
  // reads that squared alpha and translucent GUI pixels render at the
  // wrong opacity. Replace the stored alpha so the hardware sees src.a.
  bool coverage = false;
#ifdef HAVE_DVBRIDGE
  // Hades: the alpha of the picture of native Dolby Vision tells which pixels the GUI covers and
  // how much (2 - a: dvbridge_source.h), for the packer of the source transport and for the level 5
  // block that the display is sent in both: so it is a + dst (1 - a); the colour is blended as always
  coverage = dvComposite;
  if (dvComposite)
  {
    m_dvDrawnOver = true;
    m_dvGuiOver = true;
  }
#endif
  if (coverage)
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  else if (m_DRM->GetVideoPlane() && m_DRM->GetGuiPlane())
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
  else
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

  // set up orthographic projection (screen coords, Y-down)
  float w = static_cast<float>(m_guiFboWidth);
  float h = static_cast<float>(m_guiFboHeight);

  // BEGIN GUI target projection (also exercised by the GPU orientation regression).
  GLfloat proj[16] = {2.0f / w, 0, 0, 0, 0, -2.0f / h, 0, 0, 0, 0, -1, 0, -1.0f, 1.0f, 0, 1};
#ifdef HAVE_DVBRIDGE
  if (dvComposite)
  {
    // libplacebo's PQ texture stores logical top at row zero. The final HDMI
    // packing pass reverses it for EGL scanout. Compose the GUI in that same
    // logical orientation, not in the ordinary window framebuffer orientation.
    proj[5] = -proj[5];
    proj[13] = -proj[13];
  }
#endif
  // END GUI target projection

  m_compositeShader->SetProjection(proj);
  m_compositeShader->Enable();

  GLint posLoc = m_compositeShader->GetPosLoc();
  GLint texLoc = m_compositeShader->GetTexLoc();

  GLfloat vert[4][2] = {{0, 0}, {w, 0}, {w, h}, {0, h}};
  GLfloat tex[4][2] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};
  GLubyte idx[4] = {0, 1, 3, 2};

  glVertexAttribPointer(posLoc, 2, GL_FLOAT, GL_FALSE, 0, vert);
  glVertexAttribPointer(texLoc, 2, GL_FLOAT, GL_FALSE, 0, tex);
  glEnableVertexAttribArray(posLoc);
  glEnableVertexAttribArray(texLoc);

  // Hades: the GUI over the whole window's buffer, the eyes of a 3D output and what is between
  // them: their passes leave the viewport and the scissor box of the left eye's place, into which
  // the GUI of both eyes was squeezed (CWholeBuffer). Not the frame of native Dolby Vision, which
  // has its own above.
  std::optional<CWholeBuffer> whole;
#ifdef HAVE_DVBRIDGE
  if (!dvComposite)
#endif
  {
    whole.emplace(m_guiFboWidth, m_guiFboHeight);
    const RenderStereoMode stereo = GetGfxContext().GetStereoMode();
    if (stereo != RenderStereoMode::OFF && !std::exchange(m_compositeEyesTold, true))
      CLog::Log(
          LOGINFO,
          "3D ({}): the video under the GUI composited into {} is drawn in the view of each "
          "eye shown, its half or view of the picture in its place, and the GUI over the "
          "whole {}x{} frame",
          stereo == RenderStereoMode::SPLIT_HORIZONTAL ? "eyes top and bottom"
          : stereo == RenderStereoMode::INTERLACED
              ? "interlaced: eyes top and bottom, their lines interleaved as the frame goes out"
          : stereo == RenderStereoMode::SPLIT_VERTICAL ? "eyes side by side"
          : stereo == RenderStereoMode::MONO           ? "one eye, in 2D"
                                                       : "eyes in one picture",
          !m_compositeSdrWide                         ? "HDR"
          : m_compositeShader->GetSdrContainer() == 2 ? "SDR of DCI-P3"
                                                      : "SDR of BT.2020",
          m_guiFboWidth, m_guiFboHeight);
  }

#ifdef HAVE_DVBRIDGE
  // Hades: the same quad, drawn under glScissor for each rectangle of the tile mask of the GUI that
  // this frame composites (the GUI pass was left out, and the mask is that of its content): the
  // fragments inside the rectangles are those of the whole quad, and outside them the whole quad
  // discards (dvbridge_tiles.h). Any doubt (no mask yet, another GUI): the whole quad. Kodi's
  // render system keeps the scissor test on (the HDR10/HLG composite: the box of what it draws),
  // and the whole quad is drawn within that box: each rectangle is taken within it, and the box
  // and the test are left as they were (the Dolby Vision composite has the test off).
  if (m_guiCompositing)
    HdrTilesUpdate(dvComposite);
  const bool maskFits = dvComposite ? (m_tilesKind == TILES_PACKER || m_tilesKind == TILES_GUI_DV)
                                    : m_tilesKind == TILES_GUI_HDR;
  if (m_guiReusing && m_tilesUse && m_tilesGen == m_guiGen && maskFits && !m_tilesRects.empty())
  {
    const GLboolean scissorOn = glIsEnabled(GL_SCISSOR_TEST);
    GLint box[4]{};
    glGetIntegerv(GL_SCISSOR_BOX, box);
    glEnable(GL_SCISSOR_TEST);
    unsigned int drawn = 0;
    for (const auto& r : m_tilesRects)
    {
      int rect[4];
      if (!dvbridge_tiles_scissor(&r, DVBRIDGE_SOURCE_TILE, scissorOn ? box : nullptr, rect))
        continue;
      glScissor(rect[0], rect[1], rect[2], rect[3]);
      glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, idx);
      ++drawn;
    }
    glScissor(box[0], box[1], box[2], box[3]);
    if (!scissorOn)
      glDisable(GL_SCISSOR_TEST);
    m_dvGuiReuse.Scissored(drawn, dvComposite);
  }
  else
#endif
    glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, idx);

  glDisableVertexAttribArray(posLoc);
  glDisableVertexAttribArray(texLoc);

  m_compositeShader->Disable();
#ifdef HAVE_DVBRIDGE
  if (dvComposite)
  {
    glBindFramebuffer(GL_FRAMEBUFFER, previousFramebuffer);
    glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
    if (previousScissor)
      glEnable(GL_SCISSOR_TEST);
  }
#endif
}

#ifdef HAVE_DVBRIDGE
namespace
{
bool NativeDVEligible(
    bool source, bool software, bool interlaced, bool stereo, bool anyMode, bool fitsRaster = true)
{
  if (!source || software)
    return false;
  auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  const bool available = window && window->SupportsNativeDVOutput(anyMode);
  return DVBRIDGE::Eligible(available, available, source, software, interlaced, stereo, fitsRaster);
}

// Hades: the output that the user chose for the video that plays (DVBRIDGE::OutputChoice)
std::atomic<int> g_dvOutputChoice{static_cast<int>(DVBRIDGE::OutputChoice::AUTOMATIC)};
// Hades: why the video stream that plays gives no VAAPI pictures (DVBRIDGE::DecoderTook())
std::atomic<int> g_dvDecoderShortfall{static_cast<int>(DVBRIDGE::DecoderShortfall::NONE)};
// ... and the profile and base layer compatibility of its video stream (DVBRIDGE::VideoStreamOpened())
std::atomic<int> g_dvStreamProfile{0};
// Hades: the video stream of the video that plays is 3D (DVBRIDGE::StreamIs3D())
std::atomic<bool> g_dvStreamStereo{false};
// Hades: ... or SDR: no HDR type, neither PQ nor HLG, no Dolby Vision, not 3D, not of BT.2020 primaries (a
// video that the menus in Dolby Vision may carry, DVModeMoves(): CDVMenus::CarriesSdr())
std::atomic<bool> g_dvStreamSdr{false};
std::atomic<int> g_dvStreamCompatibility{0};
// ... and what its Dolby Vision is made from where it is not its own: 1 its HDR10+ metadata
// (CDVDStreamInfo::doviFromHdr10Plus), 2 the picture, measured (CDVDStreamInfo::doviMeasured)
std::atomic<int> g_dvStreamOrigin{0};
// Hades: ... and 2 because this output cannot send HDR10 (DVBRIDGE::Hdr10AsDolbyVision()); 3 an
// HLG picture converted to PQ and measured (CDVDStreamInfo::doviFromHlg,
// DVBRIDGE::HlgAsDolbyVision())
std::atomic<bool> g_dvHdr10Needed{false};
// Hades: HLG sent as Dolby Vision was said in the log for the video that plays (HlgAsDolbyVision())
std::atomic<bool> g_dvHlgTold{false};
// Hades: why the HDR10+ video that plays is not sent as Dolby Vision (Hdr10PlusAsDolbyVisionWhy(), as
// Hdr10PlusAsDolbyVision() last decided it), and whether kodi.log said so for this video
std::mutex g_dvHdr10PlusWhyLock;
std::string g_dvHdr10PlusWhy;
// Hades: ... and what sent it as Dolby Vision to a display that takes HDR10+ (Hdr10PlusAsDolbyVisionOver())
std::string g_dvHdr10PlusOver;
std::atomic<bool> g_dvHdr10PlusWhyTold{false};
// Hades: a picture of it was refused for its base layer (DVBRIDGE::BaseLayerRefused())
std::atomic<bool> g_dvBaseRefused{false};
// Hades: the pictures of the video come without their metadata (DVBRIDGE::MetadataMissing()), and the
// person was told
std::atomic<bool> g_dvMetadataMissing{false};
std::atomic<bool> g_dvMetadataMissingTold{false};
// Hades: ... and, for the labels named as in the CoreELEC builds (guilib/guiinfo/CoreELECLabels.h,
// the properties hades.src.*), what the stream is as the demuxer says it and its Dolby Vision
// configuration record (DVBRIDGE::VideoStreamOpened())
std::mutex g_dvStreamLabelsLock;
KODI::GUILIB::GUIINFO::COREELEC::StreamHdr g_dvStreamHdr{
    KODI::GUILIB::GUIINFO::COREELEC::StreamHdr::NOT_KNOWN};
KODI::GUILIB::GUIINFO::COREELEC::StreamDV g_dvStreamRecord;

KODI::GUILIB::GUIINFO::COREELEC::StreamHdr LabelsStreamHdr(StreamHdrType type)
{
  using KODI::GUILIB::GUIINFO::COREELEC::StreamHdr;
  switch (type)
  {
    case StreamHdrType::HDR_TYPE_NONE:
      return StreamHdr::NONE;
    case StreamHdrType::HDR_TYPE_HDR10:
      return StreamHdr::HDR10;
    case StreamHdrType::HDR_TYPE_HDR10PLUS:
      return StreamHdr::HDR10PLUS;
    case StreamHdrType::HDR_TYPE_DOLBYVISION:
      return StreamHdr::DOLBYVISION;
    case StreamHdrType::HDR_TYPE_HLG:
      return StreamHdr::HLG;
    default:
      return StreamHdr::NOT_KNOWN;
  }
}

bool StreamEligible(const CDVDStreamInfo& stream, bool anyMode)
{
  const bool software = (stream.codecOptions & CODEC_FORCE_SOFTWARE) != 0;
  // (Hades: nor a video sent as the HDR10+ it also is: CDVDStreamInfo::doviHdr10PlusWins; nor one
  // of a profile that does not go out natively: DVBRIDGE::NativeProfile())
  const bool chosen =
      DVBRIDGE::NativeAllowed(DVBRIDGE::GetOutputChoice()) && !stream.doviHdr10PlusWins &&
      DVBRIDGE::NativeProfile(stream.dovi.dv_profile,
                              stream.dovi.dv_profile == 20 && DVBRIDGE::SendsProfile20());
  // (Hades: not a picture bigger than the raster that the output carries, decided here, before the
  // display enters Dolby Vision: DVBRIDGE::SourceFitsRaster())
  const bool fits = DVBRIDGE::SourceFitsRaster(stream.width, stream.height);
  const bool eligible =
      chosen && NativeDVEligible(stream.dovi.dv_profile != 0, software, stream.interlaced,
                                 !stream.stereo_mode.empty(), anyMode, fits);
  CLog::Log(LOGDEBUG,
            "DVBridge: stream selection codec={} profile={} level={} software={} interlaced={} "
            "stereo={} any_mode={} chosen={} fits_raster={} selected={}; selection is provisional "
            "until kernel atomic validation",
            static_cast<int>(stream.codec), stream.dovi.dv_profile, stream.dovi.dv_level, software,
            stream.interlaced, !stream.stereo_mode.empty(), anyMode, chosen, fits, eligible);
  return eligible;
}

bool PictureEligible(const VideoPicture* picture, bool anyMode)
{
  // (not one that the user chose another output for: VideoPicture::doviNoNative; Hades: nor one
  // whose base layer cannot be composed, VideoPicture::doviBaseRefused)
  return picture && !picture->doviNoNative && !picture->doviBaseRefused &&
         NativeDVEligible(picture->doviMetadata.Data() != nullptr, false,
                          (picture->iFlags & DVP_FLAG_INTERLACED) != 0,
                          !picture->stereoMode.empty(), anyMode,
                          DVBRIDGE::SourceFitsRaster(static_cast<int>(picture->iWidth),
                                                     static_cast<int>(picture->iHeight)));
}
} // namespace

bool DVBRIDGE::SendsProfile20()
{
  const auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  return window && window->SendsDVProfile20();
}

bool DVBRIDGE::WantsNativeOutput(const VideoPicture* picture)
{
  if (PictureEligible(picture, false))
    return true;
  // Hades: ... or HDR that goes over the tunnel as YCbCr 4:2:2 at 12 bits (HDR10Tunnel.h)
  auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  return window && picture && window->Hdr10TunnelWanted(*picture);
}

bool DVBRIDGE::WantsNativeOutputMode(const CDVDStreamInfo& stream)
{
  return StreamEligible(stream, true);
}

bool DVBRIDGE::WantsNativeOutputMode(const VideoPicture* picture)
{
  return PictureEligible(picture, true);
}

bool DVBRIDGE::DisplayTakesRate(double refresh)
{
  auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  return !window || window->NativeDVTakesRate(refresh);
}

DVBRIDGE::Rasters DVBRIDGE::RastersNow()
{
  auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  return window ? window->DVRasters() : Rasters::ONLY_2160;
}

DVBRIDGE::RasterSize DVBRIDGE::RasterNow()
{
  auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  return window ? RasterOfWindow(static_cast<int>(window->GetWidth()),
                                 static_cast<int>(window->GetHeight()), window->DVRasters())
                : RasterSize();
}

namespace
{
// A remembered output still has to match the stream when it opens.
std::mutex g_dvMemoryLock;
KODI::FILMMEMORY::CFilmChoiceFile<DVBRIDGE::CDVOutputMemory> g_dvMemory{"hades-dv-output.txt"};
std::string g_dvFileKey;
std::atomic<bool> g_dvChoiceKept{false};
// Hades: the demuxer found HDR10+ metadata in the video stream that plays (DVBRIDGE::Hdr10PlusFound())
std::atomic<bool> g_dvStreamHdr10Plus{false};
// ... and it is coded with the PQ transfer or its HDR type is HDR10 or HDR10+ (VideoStreamOpened())
std::atomic<bool> g_dvStreamPq{false};
// Hades: ... or with the HLG transfer, or its HDR type is HLG (VideoStreamOpened())
std::atomic<bool> g_dvStreamHlg{false};

const char* DVChoiceName(DVBRIDGE::OutputChoice choice)
{
  using DVBRIDGE::OutputChoice;
  return choice == OutputChoice::HDR10
             ? "Dolby Vision as HDR10 (as it was kept for this file before 1.0 RC7: HDR10, or "
               "HDR10+ where \"Send it as HDR10+ where the display takes it\" says so)"
         : choice == OutputChoice::REBUILT_HDR10
             ? "Dolby Vision as HDR10 (plain HDR10, whatever \"Send it as HDR10+ where the display "
               "takes it\" says)"
         : choice == OutputChoice::REBUILT_HDR10PLUS
             ? "Dolby Vision as HDR10+ (HDR10+ measured from the rebuilt picture, whatever \"Send "
               "it as HDR10+ where the display takes it\" says)"
         : choice == OutputChoice::KODI ? "no Dolby Vision (as Kodi plays it)"
         : choice == OutputChoice::MEASURED
             ? "Dolby Vision measured from the HDR10 picture (in place of its own metadata, if any)"
         : choice == OutputChoice::DOLBY_VISION ? "Dolby Vision (for an HDR10+ video, made from "
                                                  "its HDR10+ metadata; for one with both, its own)"
         : choice == OutputChoice::HDR10PLUS
             ? "HDR10+, its own metadata (for a video with both: its Dolby Vision left aside)"
         : choice == OutputChoice::SDR
             ? "SDR, without HDR signalling, mapped as on a display without HDR (by the tone "
               "mapping method of the video)"
             : "as the settings say";
}
} // namespace

namespace
{
// Hades: the Dolby Vision video stream that plays has HDR10+ metadata of its own (DualHdr10PlusFound(),
// VideoStreamOpened()), and is sent as that HDR10+ (CDVDStreamInfo::doviHdr10PlusWins)
std::atomic<bool> g_dvStreamDual{false};
std::atomic<bool> g_dvStreamHdr10PlusWins{false};

// Hades: what the display takes, for a video with both: native Dolby Vision, and HDR10+ that can be sent
void DualDisplay(bool& nativeDV, bool& hdr10Plus)
{
  auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  nativeDV = window && window->SupportsNativeDVOutput(true);
  hdr10Plus = window && window->HDR10PlusSendable();
}

// (defined further down)
bool ConversionMappedBySettings();
DVBRIDGE::ConversionSetting ConversionSettingNow();
} // namespace

unsigned int DVBRIDGE::VideoNumber()
{
  return CDVBridgeGLES::ContentMappingVideo();
}

void DVBRIDGE::PictureProfileChanged()
{
  if (auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem()))
    window->DVProfileChanged();
}

std::optional<uint32_t> DVBRIDGE::PictureByHandRefused()
{
  const auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  return window ? window->PictureByHandRefused() : std::nullopt;
}

KODI::SETTINGS::PROFILES::COMPARE::Route DVBRIDGE::PictureProfileRoute()
{
  const auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  return window ? window->PictureProfileRoute() : KODI::SETTINGS::PROFILES::COMPARE::Route::UNKNOWN;
}

void DVBRIDGE::NewVideo()
{
  // what the user chose for the video before is not for this one (Hades: a choice kept for the
  // file that opens is taken again by FileOpened())
  if (GetOutputChoice() != OutputChoice::AUTOMATIC)
    CLog::Log(LOGINFO, "DVBridge: a new video: its output is chosen as the settings say again");
  g_dvOutputChoice = static_cast<int>(OutputChoice::AUTOMATIC);
  g_dvChoiceKept = false;
  // Hades: the automatic choice of the content mapping v4.0 is made again, once, for this video
  CDVBridgeGLES::ContentMappingNewVideo();
  g_dvStreamHdr10Plus = false;
  g_dvStreamPq = false;
  g_dvStreamHlg = false;
  g_dvStreamSdr = false;
  g_dvHlgTold = false;
  {
    std::unique_lock lock(g_dvHdr10PlusWhyLock);
    g_dvHdr10PlusWhy.clear();
    g_dvHdr10PlusOver.clear();
  }
  g_dvHdr10PlusWhyTold = false;
  {
    std::unique_lock lock(g_dvMemoryLock);
    g_dvFileKey.clear();
  }
  g_dvStreamProfile = 0;
  g_dvStreamCompatibility = 0;
  g_dvStreamDual = false;
  g_dvStreamHdr10PlusWins = false;
  g_dvStreamOrigin = 0;
  g_dvStreamStereo = false;
  {
    std::unique_lock lock(g_dvStreamLabelsLock);
    g_dvStreamHdr = KODI::GUILIB::GUIINFO::COREELEC::StreamHdr::NOT_KNOWN;
    g_dvStreamRecord = {};
  }
  g_dvDecoderShortfall = static_cast<int>(DecoderShortfall::NONE);
  g_dvBaseRefused = false;
  g_dvMetadataMissing = false;
  g_dvMetadataMissingTold = false;
  if (auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem()))
  {
    window->VideoStarted(window->DVNewVideo());
    window->DVConversionNewVideo();
  }
}

void DVBRIDGE::SetOutputChoice(OutputChoice choice)
{
  // (the user chose: what was kept for the file is replaced, KeepOutputChoice())
  g_dvChoiceKept = false;
  const int before = g_dvOutputChoice.exchange(static_cast<int>(choice));
  if (before == static_cast<int>(choice))
    return;
  CLog::Log(LOGINFO, "DVBridge: the user chose for this video: {}", DVChoiceName(choice));
  // Hades: whether a picture rebuilt for output as HDR10 goes out as HDR10 or as HDR10+ is decided
  // again by this choice, with the next one drawn so (DVConversionHDR10Plus()): the video stream
  // opens again with it, but the conversion may go on from one opening to the next
  if (auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem()))
    window->DVConversionChoiceChanged();
}

DVBRIDGE::OutputChoice DVBRIDGE::GetOutputChoice()
{
  const int choice = g_dvOutputChoice;
  return choice == static_cast<int>(OutputChoice::HDR10)           ? OutputChoice::HDR10
         : choice == static_cast<int>(OutputChoice::KODI)          ? OutputChoice::KODI
         : choice == static_cast<int>(OutputChoice::MEASURED)      ? OutputChoice::MEASURED
         : choice == static_cast<int>(OutputChoice::DOLBY_VISION)  ? OutputChoice::DOLBY_VISION
         : choice == static_cast<int>(OutputChoice::HDR10PLUS)     ? OutputChoice::HDR10PLUS
         : choice == static_cast<int>(OutputChoice::REBUILT_HDR10) ? OutputChoice::REBUILT_HDR10
         : choice == static_cast<int>(OutputChoice::REBUILT_HDR10PLUS)
             ? OutputChoice::REBUILT_HDR10PLUS
         : choice == static_cast<int>(OutputChoice::SDR) ? OutputChoice::SDR
                                                         : OutputChoice::AUTOMATIC;
}

void DVBRIDGE::FileOpened(const std::string& path,
                          const std::shared_ptr<const std::string>& directory)
{
  const std::string key = path.empty() ? std::string{}
                                       : KODI::UTILITY::CDigest::Calculate(
                                             KODI::UTILITY::CDigest::Type::SHA256, path);
  {
    std::unique_lock lock(g_dvMemoryLock);
    g_dvFileKey = key;
    g_dvMemory.Open(directory);
    if (key.empty() || !g_dvMemory.Current())
      return;
    const int kept = g_dvMemory.Find(key);
    if (kept <= 0)
      return;
    g_dvOutputChoice = kept;
    g_dvChoiceKept = true;
  }
  CLog::Log(LOGINFO,
            "DVBridge: the output chosen for this file before is chosen again: {} (it is checked "
            "when its video stream opens)",
            DVChoiceName(GetOutputChoice()));
}

void DVBRIDGE::PlayFileAsSdr()
{
  g_dvOutputChoice = static_cast<int>(OutputChoice::SDR);
  g_dvChoiceKept = true;
}

void DVBRIDGE::KeepOutputChoice()
{
  std::unique_lock lock(g_dvMemoryLock);
  const int choice = static_cast<int>(GetOutputChoice());
  if (g_dvFileKey.empty() || !g_dvMemory.Keep(g_dvFileKey, choice))
    return;
  CLog::Log(LOGINFO, "DVBridge: {} for this file from now on ({} files kept)",
            choice == 0 ? "the output is chosen as the settings say"
                        : StringUtils::Format("the output chosen is kept: {}",
                                              DVChoiceName(GetOutputChoice())),
            g_dvMemory.Size());
}

DVBRIDGE::ChoiceSource DVBRIDGE::ChoiceSourceNow()
{
  return ChoiceSourceOf(g_dvStreamProfile, g_dvStreamOrigin, g_dvStreamPq, g_dvStreamHdr10Plus,
                        g_dvStreamHlg);
}

void DVBRIDGE::Hdr10PlusFound()
{
  g_dvStreamHdr10Plus = true;
}

DVBRIDGE::DualVerdict DVBRIDGE::DualHdr10PlusFound(int profile, int compatibility)
{
  g_dvStreamDual = true;
  bool nativeDV = false;
  bool hdr10Plus = false;
  DualDisplay(nativeDV, hdr10Plus);
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  const int setting = settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDUALHDR)
                          ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDUALHDR)
                          : static_cast<int>(DualHdr::DOLBY_VISION);
  // Hades: where native output is not had, whether the settings rebuild such a video for output as HDR10
  // (as ConversionTargetOf() does with a stream of this profile and no enhancement layer, the output
  // chosen as the settings say), and whether they map it to the display
  bool rebuilt = false;
  const bool mapped = ConversionMappedBySettings();
  if (const auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
      window && !nativeDV)
  {
    const ConversionSetting conversion = ConversionSettingNow();
    rebuilt = ConversionTargetOf(window->SupportsDVConversion(), false, conversion, false,
                                 OutputChoice::AUTOMATIC, profile, compatibility, false, false,
                                 false, false,
                                 conversion != ConversionSetting::EVERY &&
                                     window->DVPlusPossible()) == ConversionTarget::HDR10;
  }
  const DualVerdict verdict = DualVerdictOf(setting, GetOutputChoice(), profile, compatibility,
                                            nativeDV, hdr10Plus, rebuilt, mapped);
  CLog::Log(LOGINFO, "DV: this video has Dolby Vision (profile {}) and HDR10+ metadata of its own: {}",
            profile, DualVerdictText(verdict, profile, compatibility, nativeDV, hdr10Plus));
  return verdict;
}

void DVBRIDGE::TwoStreamsDisplay(int& setting, bool& nativeDV, bool& hdr10Plus)
{
  DualDisplay(nativeDV, hdr10Plus);
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  setting = settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDUALHDR)
                ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDUALHDR)
                : static_cast<int>(DualHdr::DOLBY_VISION);
}

// Hades: the measurement of pictures could not be set up (DVMeasureReady()): for the decoder and
// the demuxer, which ask it as they make HDR10+ into Dolby Vision (DVBRIDGE::Hdr10PlusFillFor())
namespace
{
std::atomic<bool> g_dvMeasureUnavailable{false};
} // namespace

void DVBRIDGE::MeasurementFailed()
{
  g_dvMeasureUnavailable = true;
}

bool DVBRIDGE::MeasurementUnavailable()
{
  return g_dvMeasureUnavailable;
}

bool DVBRIDGE::StreamOutputMayBeHlg()
{
  // (VideoStreamOpened() sets these before Kodi chooses the mode of the stream)
  return g_dvStreamHlg ||
         BaseLayerTransferOf(g_dvStreamProfile, g_dvStreamCompatibility) == BASE_LAYER_HLG;
}

void DVBRIDGE::VideoStreamOpened(const CDVDStreamInfo& stream)
{
  g_dvStreamProfile = static_cast<int>(stream.dovi.dv_profile);
  g_dvMetadataMissing = false; // (its decoder begins to count again)
  // Hades: 3D, which native output never carries (StreamIs3D())
  g_dvStreamStereo = KODI::UTILS::STEREO3D::IsStereo(stream.stereo_mode);
  g_dvStreamCompatibility = static_cast<int>(stream.dovi.dv_bl_signal_compatibility_id);
  g_dvStreamOrigin = stream.doviFromHlg         ? 3
                     : stream.doviMeasured      ? 2
                     : stream.doviFromHdr10Plus ? 1
                                                : 0;
  g_dvStreamPq = stream.hdrType == StreamHdrType::HDR_TYPE_HDR10 ||
                 stream.hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS ||
                 stream.colorTransferCharacteristic == AVCOL_TRC_SMPTE2084;
  g_dvStreamHlg = stream.hdrType == StreamHdrType::HDR_TYPE_HLG ||
                  stream.colorTransferCharacteristic == AVCOL_TRC_ARIB_STD_B67;
  g_dvStreamSdr = stream.hdrType == StreamHdrType::HDR_TYPE_NONE && !g_dvStreamPq && !g_dvStreamHlg &&
                  stream.dovi.dv_profile == 0 && !stream.doviMeasured && !stream.doviFromHdr10Plus &&
                  !stream.doviFromHlg && !g_dvStreamStereo && stream.colorPrimaries != AVCOL_PRI_BT2020;
  // Hades: and whether it has HDR10+ of its own beside its Dolby Vision, and is sent as that
  // (CDVDDemuxFFmpeg::ProbeDualHdr10Plus(): known once its packets are looked at)
  g_dvStreamDual = stream.doviHdr10Plus;
  g_dvStreamHdr10PlusWins = stream.doviHdr10PlusWins;
  // Hades: a choice kept for the file holds only where it is offered for what its video stream is
  // (KeptChoiceHolds()), and where it can be had now (the display takes HDR10, native output can be
  // had); else the video plays as the settings say, as any other
  if (g_dvChoiceKept.exchange(false))
  {
    const OutputChoice kept = GetOutputChoice();
    const ChoiceSource source = ChoiceSourceNow();
    const bool ownDV = source == ChoiceSource::DOLBY_VISION;
    // Hades: its own Dolby Vision or its own HDR10+, kept for a Dolby Vision video whose packets have not
    // been looked at yet (whether it has HDR10+ of its own is known from them only: KeptChoiceHolds());
    // where it has none, either one plays it as AUTOMATIC does (DualVerdictOf())
    const bool dualKept = ownDV && !stream.doviHdr10Plus &&
                          (kept == OutputChoice::DOLBY_VISION || kept == OutputChoice::HDR10PLUS);
    // (Hades: SDR, kept for any HDR video, only where the output would send its HDR:
    // OutputChoiceAvailable())
    if (!KeptChoiceHolds(kept, source, g_dvStreamProfile, g_dvStreamCompatibility) ||
        (kept == OutputChoice::SDR && !OutputChoiceAvailable(kept)) ||
        (ownDV && !dualKept && !OutputChoiceAvailable(kept)) ||
        (!ownDV && kept != OutputChoice::KODI && kept != OutputChoice::SDR &&
         !NativeOutputAvailable()))
    {
      g_dvOutputChoice = static_cast<int>(OutputChoice::AUTOMATIC);
      CLog::Log(LOGINFO,
                "DVBridge: the output chosen for this file before ({}) is not for this video "
                "stream now: it plays as the settings say",
                DVChoiceName(kept));
    }
    else
      g_dvChoiceKept = !ownDV; // (HDR10 or HDR10+: checked again when it is made Dolby Vision)
  }
  std::unique_lock lock(g_dvStreamLabelsLock);
  g_dvStreamHdr = LabelsStreamHdr(stream.hdrType);
  const AVDOVIDecoderConfigurationRecord& record = stream.dovi;
  g_dvStreamRecord = {record.dv_profile,
                      record.dv_level,
                      record.dv_bl_signal_compatibility_id,
                      record.dv_version_major,
                      record.dv_version_minor,
                      record.rpu_present_flag != 0,
                      record.el_present_flag != 0,
                      record.bl_present_flag != 0};
}

void DVBRIDGE::BaseLayerRefused()
{
  g_dvBaseRefused = true;
}

bool DVBRIDGE::BaseLayerRefusedNow()
{
  return g_dvBaseRefused;
}

void DVBRIDGE::MetadataMissing(bool missing, bool approximate)
{
  g_dvMetadataMissing = missing;
  if (missing && approximate && !g_dvMetadataMissingTold.exchange(true))
    CGUIDialogKaiToast::QueueNotification(
        CGUIDialogKaiToast::Warning, "Dolby Vision",
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(67106), 12000);
}

bool DVBRIDGE::MetadataMissingNow()
{
  return g_dvMetadataMissing;
}

void DVBRIDGE::DecoderTook(bool hardware, bool cpuPictures, const CDVDStreamInfo& stream)
{
  // What decides whether VAAPI decodes a stream (VAAPI.cpp): the hardware decoder "vaapi" is there
  // (the GPU has VAAPI), "Allow hardware acceleration - VAAPI" is on (CDecoder::Create()), and so
  // is the setting of VAAPI for the codec of the stream, which counts only when it is shown
  // (CDecoder::Open()); and then the driver has to decode that stream.
  constexpr auto USEVAAPI = "videoplayer.usevaapi";
  const char* codec = stream.codec == AV_CODEC_ID_HEVC  ? "videoplayer.usevaapihevc"
                      : stream.codec == AV_CODEC_ID_AV1  ? "videoplayer.usevaapiav1"
                      : stream.codec == AV_CODEC_ID_H264 ? "videoplayer.usevaapiavc"
                                                         : nullptr;
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  const auto accels = CDVDFactoryCodec::GetHWAccels();
  const bool there = std::find(accels.begin(), accels.end(), "vaapi") != accels.end();
  const bool vaapiOn = !settings || !settings->GetSetting(USEVAAPI) || settings->GetBool(USEVAAPI);
  const auto codecSetting = settings && codec ? settings->GetSetting(codec) : nullptr;
  const bool codecOn = !codecSetting || (settings->GetBool(codec) && codecSetting->IsVisible());
  const DecoderShortfall shortfall = DecoderShortfallOf(hardware, there, vaapiOn, codecOn);
  // Hades: single-layer Dolby Vision that the processor decodes goes to the bridge all the same,
  // from the planes that Kodi's own renderer uploads (DVBRIDGE::CpuPicturesEligible()): no shortfall
  g_dvDecoderShortfall = static_cast<int>(cpuPictures ? DecoderShortfall::NONE : shortfall);
  if (shortfall == DecoderShortfall::NONE)
    return;
  if (cpuPictures)
  {
    CLog::Log(
        LOGINFO,
        "DVBridge: this Dolby Vision stream (profile {}, single-layer) is decoded by the "
        "processor ({}): its pictures go to native Dolby Vision output and to its "
        "reconstruction from the planes that Kodi uploads for its own renderer, the same "
        "codes as a VAAPI surface. A processor that cannot keep up drops pictures, as with "
        "any video that it decodes",
        stream.dovi.dv_profile,
        shortfall == DecoderShortfall::VAAPI_OFF
            ? "\"Allow hardware acceleration - VAAPI\" is off in the settings, Player > Videos"
        : shortfall == DecoderShortfall::CODEC_OFF
            ? StringUtils::Format("VAAPI is off for its codec in the settings ({})", codec)
        : there ? "VAAPI could not decode it"
                : "there is no VAAPI for this graphics card");
    return;
  }
  CLog::Log(LOGWARNING,
            "DVBridge: this Dolby Vision stream is decoded by the processor ({}): native Dolby "
            "Vision output, and its reconstruction for output as HDR10 or mapped to SDR, need its "
            "pictures decoded with VAAPI; it plays as Kodi plays it",
            shortfall == DecoderShortfall::VAAPI_OFF
                ? "\"Allow hardware acceleration - VAAPI\" is off in the settings, Player > Videos"
            : shortfall == DecoderShortfall::CODEC_OFF
                ? StringUtils::Format("VAAPI is off for its codec in the settings ({})", codec)
            : there ? "VAAPI could not decode it"
                    : "there is no VAAPI for this graphics card");
}

DVBRIDGE::DecoderShortfall DVBRIDGE::DecoderShortfallNow()
{
  const int shortfall = g_dvDecoderShortfall;
  return shortfall == static_cast<int>(DecoderShortfall::VAAPI_OFF)   ? DecoderShortfall::VAAPI_OFF
         : shortfall == static_cast<int>(DecoderShortfall::CODEC_OFF) ? DecoderShortfall::CODEC_OFF
         : shortfall == static_cast<int>(DecoderShortfall::SOFTWARE)  ? DecoderShortfall::SOFTWARE
                                                                      : DecoderShortfall::NONE;
}

namespace
{
// Hades: the settings map Dolby Vision rebuilt as HDR10 to the display
// (videoscreen.hadesdvhdr10map), as the list of "Dolby Vision output (this video)" names it ("Dolby
// Vision as HDR10 (N cd/m²)"): HDR10+ is never sent then (DVBRIDGE::RebuiltHdr10PlusOf())
bool ConversionMappedBySettings()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  return settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10MAP) &&
         settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10MAP) != 0;
}
} // namespace

bool DVBRIDGE::OutputChoiceAvailable(OutputChoice choice)
{
  // (not as Kodi plays it where that has the wrong colours: OutputChoiceOffered(); Hades: and what
  // is offered for an HDR10 or HDR10+ video, ChoiceOffered())
  const ChoiceSource source = ChoiceSourceNow();
  if (!ChoiceOffered(choice, source, g_dvStreamProfile, g_dvStreamCompatibility, g_dvStreamDual))
    return false;
  // Hades: SDR, for any HDR video, where the output would send its HDR (elsewhere it goes out as SDR
  // anyway); one whose base layer is no picture by itself (profile 5) only where it can be rebuilt
  // and mapped to SDR, its one picture
  if (choice == OutputChoice::SDR)
  {
    const auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
    if (!window || !window->HdrAsSdrChoosable())
      return false;
    return source != ChoiceSource::DOLBY_VISION ||
           !BaseLayerIsNoPicture(g_dvStreamProfile, g_dvStreamCompatibility) ||
           window->DVConversionToSdrChosen();
  }
  // Hades: for an HDR10, HDR10+ or HLG video, Dolby Vision (measured, made from its HDR10+
  // metadata, or converted from HLG) where native output can be had; as Kodi plays it, where that
  // is not what the settings give anyway: where native output can be had (without it, Kodi's own
  // output is what AUTOMATIC gives)
  // (Hades: a 3D video has no choice of native Dolby Vision, nor of "as Kodi plays it" that would
  // be the same as the settings' then: StreamIs3D())
  if (source == ChoiceSource::HDR10 || source == ChoiceSource::HDR10PLUS ||
      source == ChoiceSource::HLG)
    return choice == OutputChoice::AUTOMATIC || (!StreamIs3D() && NativeOutputAvailable());
  if (StreamIs3D() && (NativeChoice(choice) || choice == OutputChoice::HDR10PLUS))
    return false;
  // Hades: measured in place of the stream's own metadata: where its Dolby Vision is its own (not
  // made from HDR10+ nor measured already), and native output can be had (what it is sent with)
  if (choice == OutputChoice::MEASURED)
    return g_dvStreamOrigin == 0 && NativeOutputAvailable();
  // Hades: for a video with both Dolby Vision and HDR10+ of its own, either of them where the display
  // takes both (DualVerdictOf())
  if (choice == OutputChoice::DOLBY_VISION || choice == OutputChoice::HDR10PLUS)
  {
    bool nativeDV = false;
    bool hdr10Plus = false;
    DualDisplay(nativeDV, hdr10Plus);
    return nativeDV && hdr10Plus;
  }
  if (choice != OutputChoice::HDR10 && choice != OutputChoice::REBUILT_HDR10 &&
      choice != OutputChoice::REBUILT_HDR10PLUS)
    return true;
  const auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  // Hades: as HDR10+ where, besides, the display takes HDR10+ and the picture is not mapped to it
  if (choice == OutputChoice::REBUILT_HDR10PLUS)
    return window &&
           RebuiltHdr10PlusOffered(window->SupportsDVConversion(), window->HDR10PlusSendable(),
                                   ConversionMappedBySettings());
  return window && window->SupportsDVConversion();
}

bool DVBRIDGE::StreamIs3D()
{
  return g_dvStreamStereo;
}

bool DVBRIDGE::NativeOutputAvailable()
{
  const auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  return window && window->SupportsNativeDVOutput(true);
}

namespace
{
std::shared_ptr<CSettings> SettingsNow()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  return component ? component->GetSettings() : nullptr;
}

bool BoolSetting(const std::shared_ptr<CSettings>& settings, const char* id, bool absent)
{
  return settings && settings->GetSetting(id) ? settings->GetBool(id) : absent;
}

// Hades: an SDR video goes out in Dolby Vision with the menus (videoscreen.hadesdvsdrvideo, Expert, off by
// default; CDVMenus::CarriesSdr())
bool DVMenusSdrSetting()
{
  return BoolSetting(SettingsNow(), CSettings::SETTING_VIDEOSCREEN_HADESDVSDRVIDEO, false);
}

// Hades: the video a picture is of, for its picture profile (settings/HadesProfilesKodi.h): the number it
// was decoded with, or the video of now
unsigned int ProfileVideoOf(const VideoPicture& picture)
{
  return picture.doviVideo ? picture.doviVideo : DVBRIDGE::VideoNumber();
}

// Hades: a setting as the picture profile of a video gives it (decided with its first picture:
// settings/HadesProfilesKodi.h), or as it is; profiled: set where the profile gave it (the video analyser
// then compares with the settings saved: KODI::SETTINGS::PROFILES::SETTINGS_SAVED)
int ProfileInt(const std::shared_ptr<CSettings>& settings,
               const char* id,
               unsigned int video,
               int absent,
               bool* profiled = nullptr)
{
  if (const std::optional<int> value = KODI::SETTINGS::PROFILES::Override(id, video))
  {
    if (profiled)
      *profiled = true;
    return *value;
  }
  return settings && settings->GetSetting(id) ? settings->GetInt(id) : absent;
}

bool ProfileBool(const std::shared_ptr<CSettings>& settings,
                 const char* id,
                 unsigned int video,
                 bool absent,
                 bool* profiled = nullptr)
{
  if (const std::optional<int> value = KODI::SETTINGS::PROFILES::Override(id, video))
  {
    if (profiled)
      *profiled = true;
    return *value != 0;
  }
  return BoolSetting(settings, id, absent);
}

// Hades: where brighter than mastered starts and how much of its rise it gives (videoscreen.hadesdvbrighterstart and
// videoscreen.hadesdvbrighteramount), for every setting that takes a scene up on its curve: start in cd/m2 (0 at the
// default, 100) and held, the percent of the rise held back (0 at the default, all of it given), as
// dvbridge_brighter_curve_shaped() of dvbridge_gl_pack.h takes them
void DVBrighterShape(const std::shared_ptr<CSettings>& settings, unsigned int video, int& start, int& held)
{
  const int from = ProfileInt(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVBRIGHTERSTART, video,
                              DVBRIDGE_BRIGHTER_START_MIN);
  const int amount = ProfileInt(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVBRIGHTERAMOUNT, video, 100);
  start = from > DVBRIDGE_BRIGHTER_START_MIN ? std::min(from, DVBRIDGE_BRIGHTER_START_MAX) : 0;
  held = 100 - std::clamp(amount, 0, 100);
}

// ... for the log: where it starts and how much it gives, where they are not at their defaults
std::string DVBrighterShapeText(int start, int held)
{
  std::string text;
  if (start)
    text += StringUtils::Format(", from {} cd/m2 (videoscreen.hadesdvbrighterstart)", start);
  if (held)
    text += StringUtils::Format(", {} % of its rise (videoscreen.hadesdvbrighteramount)", 100 - held);
  return text;
}

// Hades: what of the engine of native output the picture profile of the video of now gives (the trims
// sent, the black lifted, brighter than mastered in standard output): read when native output starts
// (DVEngineRead()), and again when a profile is chosen by hand for the video or the next video takes the
// output over (DVProfileReread())
void DVProfileEngineRead(const std::shared_ptr<CSettings>& settings, CDVEngineSettings::Read& read)
{
  const unsigned int video = DVBRIDGE::VideoNumber();
  read.trims = !ProfileBool(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVNOTRIMS, video, false);
  read.blackLift = ProfileInt(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVBLACKLIFT, video, 0);
  read.brighter = ProfileInt(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVBRIGHTER, video, 0);
  DVBrighterShape(settings, video, read.brighterStart, read.brighterHeld);
}

// Hades: Dolby Vision rebuilt as HDR10 is sent as HDR10+ (videoscreen.hadesdvashdr10plus) only
// while the setting it is under is on, as the settings window shows it (greyed out while "Dolby
// Vision as HDR10 when needed" is off): with that off, a stream whose base layer is no picture by
// itself is rebuilt all the same (DVBRIDGE::ConversionSettingOf()), and goes out as plain HDR10
bool Hdr10PlusSettingOn(const std::shared_ptr<CSettings>& settings)
{
  return BoolSetting(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVASHDR10, true) &&
         BoolSetting(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVASHDR10PLUS, false);
}

DVBRIDGE::ConversionSetting ConversionSettingNow()
{
  const auto settings = SettingsNow();
  // (without the settings: as their defaults say)
  return DVBRIDGE::ConversionSettingOf(
      BoolSetting(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVASHDR10, true),
      BoolSetting(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVASHDR10FEL, false),
      settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10MAP) &&
          settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10MAP) != 0);
}

// Hades: what advancedsettings.xml says of the composition: <dvccmcomposer>false</dvccmcomposer>
// asks for libplacebo's reshaping, as the setting can (videoscreen.hadesdvcomposer)
bool AdvancedCCMComposer(const CAdvancedSettings& advanced)
{
  return advanced.m_videoDVCCMComposer;
}

// Hades: the composition of a picture rebuilt for output as HDR10, as the settings say now (a
// bridge for it takes it when it is made, CWinSystemGbmGLESContext::RenderDVConversion(); native
// output reads it when it starts, CWinSystemGbmGLESContext::DVEngineRead())
bool ConversionComposerCCM()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
  CDVEngineSettings::Read read;
  read.composer = settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVCOMPOSER)
                      ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVCOMPOSER)
                      : 0;
  CDVEngineSettings::Advanced fromFile;
  if (advanced)
    fromFile.ccmComposer = AdvancedCCMComposer(*advanced);
  return CDVEngineSettings::Resolve(read, fromFile).ccmComposer;
}

// Hades: the gamut mapping table of a picture rebuilt for output as HDR10 or mapped to SDR, as the
// settings say now (videoscreen.hadesdvgamutfine): a bridge for it takes it when it is made; native
// output reads it when it starts (CWinSystemGbmGLESContext::DVEngineRead())
bool ConversionFineGamut()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  return BoolSetting(component ? component->GetSettings() : nullptr,
                     CSettings::SETTING_VIDEOSCREEN_HADESDVGAMUTFINE, false);
}
} // namespace

DVBRIDGE::OutputChoice DVBRIDGE::ListedOutputChoice()
{
  return ListedOutputChoiceOf(GetOutputChoice(),
                              OutputChoiceAvailable(OutputChoice::REBUILT_HDR10PLUS),
                              Hdr10PlusSettingOn(SettingsNow()));
}

DVBRIDGE::ConversionTarget DVBRIDGE::ConversionTargetOf(const CDVDStreamInfo& stream,
                                                        int toneMapMethod)
{
  // As HDR10 only where the picture can be sent as HDR10; on an output that does not take it,
  // mapped to SDR where the base layer is no picture by itself (Hades: or is HDR10, with the tone
  // mapping method of a reference display), and otherwise the stream goes to the decoder it went
  // to before, which decodes it as before.
  const auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  // (Hades: never a video sent as the HDR10+ it also is: CDVDStreamInfo::doviHdr10PlusWins)
  if (!window || stream.doviHdr10PlusWins)
    return ConversionTarget::NONE;
  // (Hades: profile 8.1 and 10.1 too where Dolby Vision goes out as HDR10+, DVPlusPossible(); not while
  // the conversion is mapped to the display, which rebuilds every stream anyway, nor with the
  // choices of the video that rebuild every stream, DVBRIDGE::RebuiltChoice())
  const ConversionSetting setting = ConversionSettingNow();
  // (Hades: SDR, the user's choice for the video, maps it to SDR also on an output that takes HDR10,
  // where it can be reconstructed so: DVConversionToSdrChosen())
  OutputChoice choice = GetOutputChoice();
  // Hades: a 3D video (KODI::UTILS::STEREO3D): mapped to SDR where the choice for 3D video asks for SDR, whatever
  // choice was made for the video itself but Kodi's own output (ChoiceFor3D(): the output signals SDR for it by the
  // same choice, HdrAsSdr()), and reconstructed where the bridge
  // draws its pictures a view at a time (StereoBridgeTakes(): one whose base layer is no picture by itself, a Dolby
  // Vision 3D film of profile 20, in any way of showing 3D; another where the eyes are not mixed, by the rules of 2D).
  // Its two views decoded (MV-HEVC) come side by side, each of the stream's own size.
  const bool stereo = !stream.stereo_mode.empty() && stream.stereo_mode != "mono";
  bool stereoKept = stereo;
  if (stereo)
  {
    namespace S = KODI::UTILS::STEREO3D;
    choice = ChoiceFor3D(choice, window->Stereo3DAsSdr() && window->HdrAsSdrChoosable());
    const S::Packing packing = S::PackingOf(stream.stereo_mode);
    const S::Size view = stream.multiview ? S::Size{stream.width, stream.height}
                                          : S::ViewSize(packing, stream.width, stream.height);
    stereoKept =
        packing == S::Packing::NONE ||
        !window->StereoBridgeTakes(
            BaseLayerIsNoPicture(stream.dovi.dv_profile, stream.dovi.dv_bl_signal_compatibility_id),
            view.width, view.height);
  }
  return ConversionTargetOf(
      window->SupportsDVConversion(),
      window->SupportsDVConversionToSdr() ||
          (choice == OutputChoice::SDR && window->DVConversionToSdrChosen()),
      setting, IsReferenceToneMapMethod(toneMapMethod), choice, stream.dovi.dv_profile,
      stream.dovi.dv_bl_signal_compatibility_id, stream.dovi.el_present_flag != 0,
      (stream.codecOptions & CODEC_FORCE_SOFTWARE) != 0, stream.interlaced, stereoKept,
      setting != ConversionSetting::EVERY && window->DVPlusPossible());
}

bool DVBRIDGE::Stereo3DAsSdrOf(const CDVDStreamInfo& stream)
{
  const auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  return window && !stream.stereo_mode.empty() && stream.stereo_mode != "mono" &&
         window->Stereo3DAsSdr() && window->HdrAsSdrChoosable();
}

bool DVBRIDGE::ConversionEligible(const CDVDStreamInfo& stream, int toneMapMethod)
{
  return ConversionTargetOf(stream, toneMapMethod) != ConversionTarget::NONE;
}

bool DVBRIDGE::Hdr10AsDolbyVision()
{
  // Hades: or the user chose it for the video (MEASURED), whatever the setting says; never with
  // another choice than that or AUTOMATIC (Hdr10AsDolbyVisionFor())
  const OutputChoice choice = GetOutputChoice();
  const bool setting =
      BoolSetting(SettingsNow(), CSettings::SETTING_VIDEOSCREEN_HADESDVFROMHDR10, false);
  if (choice != OutputChoice::AUTOMATIC && choice != OutputChoice::MEASURED)
    return false;
  auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  if (!window)
    return false;
  if (Hdr10AsDolbyVisionFor(setting, choice, true))
  {
    g_dvHdr10Needed = false;
    return window->SupportsNativeDVOutput(true);
  }
  // Hades: with the setting off and no choice made for the video (AUTOMATIC), where this output
  // cannot send HDR10 at all (its connector has no HDR_OUTPUT_METADATA, as
  // i915 has none for HDMI of display version 9 in Linux 7.3, intel_hdmi.c) and the display takes
  // Dolby Vision, an HDR10 video goes out as Dolby Vision measured from its picture, as "Dolby Vision
  // as HDR10 when needed" does the other way: without it Kodi maps it to SDR. Not where the display
  // takes HDR10, nor with <video><dvfromhdr10whenneeded>false</dvfromhdr10whenneeded></video> in
  // advancedsettings.xml (for a comparison).
  const auto component = CServiceBroker::GetSettingsComponent();
  const bool allowed =
      !component || component->GetAdvancedSettings()->m_videoDVFromHdr10WhenNeeded;
  const bool needed = allowed && !window->IsHDRDisplay() && window->SupportsNativeDVOutput(true);
  if (needed && !g_dvHdr10Needed.exchange(true))
    CLog::Log(LOGINFO,
              "DVBridge: this output cannot send HDR10 (its connector has no HDR_OUTPUT_METADATA, or "
              "the display declares no HDR10) and the display takes Dolby Vision: an HDR10 video goes "
              "out as Dolby Vision measured from its picture (HDR10 as Dolby Vision, when needed), "
              "where Kodi would map it to SDR");
  else if (!needed)
    g_dvHdr10Needed = false;
  return needed;
}

bool DVBRIDGE::HlgAsDolbyVision()
{
  // (the setting first: the display is not asked about where it says off)
  const auto settings = SettingsNow();
  const auto mode = static_cast<HlgMode>(
      settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESHLGASDV)
          ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESHLGASDV)
          : static_cast<int>(HlgMode::AUTO));
  // (Hades: "HLG as Dolby Vision", the user's choice for the video, stands for the setting)
  const OutputChoice choice = GetOutputChoice();
  const bool chosen = choice == OutputChoice::DOLBY_VISION;
  if (mode == HlgMode::OFF && !chosen)
    return false;
  auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  if (!window)
    return false;
  // Hades: where the output cannot send HLG (its connector has no HDR_OUTPUT_METADATA, as i915 has
  // none for HDMI of display version 9 in Linux 7.3, or the display declares no HLG), as
  // Hdr10AsDolbyVision() asks it of HDR10. Not with <video><dvfromhdr10whenneeded>false</...>
  // in advancedsettings.xml (for a comparison), which holds for both.
  const bool hlgSendable =
      window->IsHDRDisplay() && window->GetDisplayHDRCapabilities().SupportsHLG();
  const auto component = CServiceBroker::GetSettingsComponent();
  const bool allowed = !component || component->GetAdvancedSettings()->m_videoDVFromHdr10WhenNeeded;
  bool on =
      HlgAsDolbyVisionFor(mode, choice, window->SupportsNativeDVOutput(true), hlgSendable, allowed);
  // Hades: Automatic makes Dolby Vision of HLG so that it keeps its HDR where it cannot be sent as
  // HLG; where the user chose to play HLG as SDR (videoscreen.hadeshdrassdr, taken for this video by
  // the window system: only where its HDR output is on) it goes out as SDR, as chosen. On is a choice
  // of its own, and stays (and so does the user's choice for the video).
  if (on && !chosen && mode == HlgMode::AUTO &&
      HdrAsSdrFor(window->HdrAsSdrSetting(), false, false, true))
  {
    on = false;
    if (!g_dvHlgTold.exchange(true))
      CLog::Log(LOGINFO,
                "DVBridge: HLG as Dolby Vision is automatic and this output cannot send HLG, but the "
                "user chose to play HLG as SDR (videoscreen.hadeshdrassdr): the HLG video goes out as "
                "SDR, not as Dolby Vision");
  }
  if (on && !g_dvHlgTold.exchange(true))
  {
    if (chosen)
      CLog::Log(LOGINFO,
                "DVBridge: the user chose HLG as Dolby Vision for this video and the display takes "
                "Dolby Vision: the HLG video goes out as Dolby Vision, its picture converted to PQ "
                "as the BT.2100 reference display shows HLG (1000 cd/m2, system gamma 1.2; in "
                "Low-Latency, a display of its own peak) and its metadata measured from that "
                "picture, whatever videoscreen.hadeshlgasdv says");
    else if (mode == HlgMode::ON)
      CLog::Log(
          LOGINFO,
          "DVBridge: HLG as Dolby Vision is on (videoscreen.hadeshlgasdv) and the display takes "
          "Dolby Vision: an HLG video goes out as Dolby Vision, its picture converted to PQ as "
          "the BT.2100 reference display shows HLG (1000 cd/m2, system gamma 1.2; in "
          "Low-Latency, a display of its own peak) and its metadata measured from that "
          "picture; this changes the picture on purpose, and with the setting off HLG plays "
          "as HLG");
    else
      CLog::Log(
          LOGINFO,
          "DVBridge: this output cannot send HLG (its connector has no HDR_OUTPUT_METADATA, or "
          "the display declares no HLG) and the display takes Dolby Vision: an HLG video goes "
          "out as Dolby Vision, its picture converted to PQ as the BT.2100 reference display "
          "shows HLG and its metadata measured from that picture (HLG as Dolby Vision, "
          "automatic, videoscreen.hadeshlgasdv), where Kodi would map it to SDR. Off in the "
          "setting keeps it as HLG");
  }
  return on;
}

bool DVBRIDGE::Hdr10PlusAsDolbyVision()
{
  // (the setting and the choice of the video first: the display is not asked about where they say
  // no. Hades: the user's choice for the video, DOLBY_VISION, stands for the setting, also where the
  // display takes HDR10+; any choice but that and AUTOMATIC keeps the stream as it is. The setting
  // has three values since 1.2.3, Hdr10PlusMode: without the settings, off, its default)
  const OutputChoice choice = GetOutputChoice();
  const bool chosen = choice == OutputChoice::DOLBY_VISION;
  const auto settings = SettingsNow();
  const Hdr10PlusMode mode =
      settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVFROMHDR10PLUSMODE)
          ? Hdr10PlusModeOf(
                settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVFROMHDR10PLUSMODE))
          : Hdr10PlusMode::OFF;
  auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  const bool wanted = chosen || (choice == OutputChoice::AUTOMATIC && mode != Hdr10PlusMode::OFF);
  const bool native = wanted && window && window->SupportsNativeDVOutput(true);
  // (asked also where the choice of the video or "always" sends it as Dolby Vision all the same: the
  // player information and kodi.log then say that the display took HDR10+)
  const bool takesHdr10Plus = native && window->GetDisplayHDRCapabilities().SupportsHDR10Plus();
  // Hades: and why not, or what sent it as Dolby Vision to a display that takes HDR10+, for the
  // player information and once a video in kodi.log (the demuxer asks when it has looked at the
  // stream, not for each picture)
  const std::string why = Hdr10PlusAsDolbyVisionWhy(mode, choice, native, takesHdr10Plus);
  const std::string over = Hdr10PlusAsDolbyVisionOver(mode, choice, native, takesHdr10Plus);
  {
    std::unique_lock lock(g_dvHdr10PlusWhyLock);
    g_dvHdr10PlusWhy = why;
    g_dvHdr10PlusOver = over;
  }
  if ((!why.empty() || !over.empty()) && !g_dvHdr10PlusWhyTold.exchange(true))
  {
    if (why == "off")
      CLog::Log(LOGINFO, "DVBridge: an HDR10+ video is not sent as Dolby Vision: \"Play HDR10+ "
                         "videos as Dolby Vision\" is off (videoscreen.hadesdvfromhdr10plusmode)");
    else if (why == "choice")
      CLog::Log(LOGINFO, "DVBridge: an HDR10+ video is not sent as Dolby Vision: another output "
                         "was chosen for this video");
    else if (why == "hdr10plus")
      CLog::Log(LOGINFO,
                "DVBridge: an HDR10+ video is not sent as Dolby Vision: the display takes HDR10+ "
                "and gets the video's own HDR10+ metadata (\"Play HDR10+ videos as Dolby Vision\" "
                "is \"Where the display has no HDR10+\"); Always in that setting, or Dolby Vision "
                "in \"HDR output (this video)\" for this video, sends it as Dolby Vision");
    else if (over == "always")
      CLog::Log(LOGINFO,
                "DVBridge: an HDR10+ video is sent as Dolby Vision although the display takes "
                "HDR10+: \"Play HDR10+ videos as Dolby Vision\" is Always "
                "(videoscreen.hadesdvfromhdr10plusmode), a personal preference. Its own HDR10+ "
                "would be the more faithful picture (the studio's tone curve, target display and "
                "windows do not carry over to Dolby Vision): \"Where the display has no HDR10+\" "
                "sends it as HDR10+");
    else if (over == "choice")
      CLog::Log(LOGINFO,
                "DVBridge: an HDR10+ video is sent as Dolby Vision although the display takes "
                "HDR10+: Dolby Vision was chosen for this video (\"HDR output (this video)\")");
    else
      CLog::Log(LOGINFO,
                "DVBridge: an HDR10+ video is not sent as Dolby Vision: this output has no native "
                "Dolby Vision ({}; the line of native Dolby Vision output above says why)",
                window ? window->NativeDVOutputReason() : std::string("no window system"));
  }
  return why.empty();
}

std::string DVBRIDGE::Hdr10PlusAsDolbyVisionWhyNow()
{
  std::unique_lock lock(g_dvHdr10PlusWhyLock);
  return g_dvHdr10PlusWhy;
}

std::string DVBRIDGE::Hdr10PlusAsDolbyVisionOverNow()
{
  std::unique_lock lock(g_dvHdr10PlusWhyLock);
  return g_dvHdr10PlusOver;
}

std::string DVBRIDGE::MadeDolbyVisionFromNow()
{
  // (as the player information says it, hades.dv.origin, for a stream whose Dolby Vision is not its own)
  const int origin = g_dvStreamOrigin;
  return origin == 3   ? "measuredhlg"
         : origin == 2 ? (g_dvHdr10Needed ? "measuredauto" : "measured")
         : origin == 1 ? "hdr10plus"
                       : "";
}

bool DVBRIDGE::WantsConversion(const VideoPicture* picture, int toneMapMethod)
{
  // Not by whether this picture has its metadata: one without it is only not reconstructed, and
  // the decoder moves a stream whose metadata stays missing to the ordinary output by changing
  // its hdrType. (Hades: and only for what it was decoded for, HDR10 or SDR, while the output
  // still takes that; to SDR, by the tone mapping method of the video now: SdrConversionHolds())
  auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  // (Hades: nor a picture whose base layer cannot be composed: VideoPicture::doviBaseRefused)
  // (Hades: a picture of a 3D video where the bridge draws it a view at a time: StereoPictureTaken(); mapped to SDR
  // on an output that takes HDR where the choice for 3D video asks for it, HdrAsSdr())
  return window && picture && picture->doviConvert && !picture->doviBaseRefused &&
         picture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION &&
         !(picture->iFlags & DVP_FLAG_INTERLACED) &&
         (!KODI::UTILS::STEREO3D::IsStereo(picture->stereoMode) ||
          window->StereoPictureTaken(*picture, !picture->doviBaseIsPicture)) &&
         (picture->doviConvertSdr ? (window->SupportsDVConversionToSdr() ||
                                     ((picture->hdrAsSdrChosen ||
                                       (KODI::UTILS::STEREO3D::IsStereo(picture->stereoMode) &&
                                        window->Stereo3DAsSdr())) &&
                                      window->DVConversionToSdrChosen())) &&
                                        SdrConversionHolds(picture->doviBaseIsPicture,
                                                           IsReferenceToneMapMethod(toneMapMethod))
                                  : window->SupportsDVConversion());
}

void DVBRIDGE::ConversionFailed(const char* reason, ConversionGiveUpCause cause)
{
  if (auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem()))
    window->DisableDVConversion(reason, cause);
}

bool DVBRIDGE::ConversionWithheld()
{
  const auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  return window && window->DVConversionWithheld();
}

void DVBRIDGE::ConversionHdr10Refused(const char* reason)
{
  if (auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem()))
    window->RefuseDVConversionHdr10(reason);
}

bool DVBRIDGE::ConversionHdr10WasRefused()
{
  const auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  return window && window->DVConversionHdr10Refused();
}

bool DVBRIDGE::WantsPlainMapping(const VideoPicture* picture, int toneMapMethod)
{
  const auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  if (!window || !picture)
    return false;
  const bool peak =
      (picture->hasDisplayMetadata && picture->displayMetadata.has_luminance &&
       picture->displayMetadata.max_luminance.den &&
       UsablePeak(av_q2d(picture->displayMetadata.max_luminance))) ||
      (picture->hasLightMetadata && UsablePeak(picture->lightMetadata.MaxCLL));
  // (Hades: on an output that takes no HDR, or, where it does, for a picture that the user chose to
  // send as SDR: CWinSystemGbmGLESContext::HdrAsSdr())
  return PlainMappingEligible(
      window->SupportsPlainMapping() || window->PlainMappingChosen(*picture),
      IsReferenceToneMapMethod(toneMapMethod),
      picture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION && !picture->doviBaseIsPicture,
      picture->color_transfer == AVCOL_TRC_SMPTE2084,
      picture->color_transfer == AVCOL_TRC_ARIB_STD_B67,
      picture->color_primaries == AVCOL_PRI_BT2020, picture->color_space == AVCOL_SPC_BT2020_NCL,
      peak, (picture->iFlags & DVP_FLAG_INTERLACED) != 0,
      // (Hades: a picture of a 3D video where the bridge draws it a view at a time: StereoPictureTaken())
      KODI::UTILS::STEREO3D::IsStereo(picture->stereoMode) &&
          !window->StereoPictureTaken(*picture, false));
}

bool DVBRIDGE::WantsHdr10Adapt(const VideoPicture* picture)
{
  auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  return window && picture && window->Hdr10AdaptWanted(*picture);
}

bool DVBRIDGE::HdrAsSdrOfStream(bool dolbyVision, bool pq, bool hlg)
{
  const auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  // (Hades: or the user chose SDR for this video, OutputChoice::SDR: any HDR stream, Dolby Vision
  // too, as its pictures will be, VideoPicture::hdrAsSdrChosen)
  return window && ((GetOutputChoice() == OutputChoice::SDR && window->HdrAsSdrChoosable() &&
                     (dolbyVision || pq || hlg)) ||
                    HdrAsSdrFor(window->HdrAsSdrSetting(), dolbyVision, pq, hlg));
}

bool CWinSystemGbmGLESContext::DVConversionToSdrChosen() const
{
  return HdrAsSdrChoosable() && m_renderableType == EGL_OPENGL_ES3_BIT && !m_dvConvertDisabled;
}

bool CWinSystemGbmGLESContext::HdrAsSdr(const VideoPicture& picture) const
{
  const bool pq = picture.color_transfer == AVCOL_TRC_SMPTE2084;
  const bool hlg = picture.color_transfer == AVCOL_TRC_ARIB_STD_B67;
  // Hades: the user chose SDR for this video (OutputChoice::SDR, as its pictures were decoded): any
  // HDR picture, of Dolby Vision too (one rebuilt for SDR is no PQ picture by then)
  if (picture.hdrAsSdrChosen && (pq || hlg) && HdrAsSdrChoosable())
  {
    if (!m_hdrAsSdrTold.exchange(true))
      CLog::Log(LOGINFO,
                "HDR output: this {} video goes out as SDR, without HDR signalling, as the user "
                "chose for this video (\"As SDR\"), on an output that takes HDR; its picture is "
                "mapped to SDR as on a display without HDR: by the bridge with the tone mapping "
                "\"Reference (BT.2390)\" (to the display that videoscreen.hadesdvsdrtarget says), "
                "by Kodi with its own methods",
                picture.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION
                    ? "Dolby Vision (its base layer)"
                : hlg ? "HLG"
                      : "PQ (HDR10 or HDR10+)");
    return true;
  }
  const int setting = m_hdrAsSdr.load(std::memory_order_relaxed);
  // Hades: a picture of a 3D video, on an output that takes its HDR: as the choice for 3D video says
  // (videoscreen.hades3dcolour), over "Play HDR videos as SDR"; Automatic by what Check this setup
  // found of HDR in 3D on this display, SDR until it has (Stereo3DVideo.h)
  if ((pq || hlg) && KODI::UTILS::STEREO3D::IsStereo(picture.stereoMode) && HdrAsSdrChoosable())
  {
    namespace S = KODI::UTILS::STEREO3D;
    const S::Choice choice = Stereo3DChoice();
    const S::HdrIn3D display = Stereo3DHdr();
    const bool dolbyVision = picture.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION;
    const bool bySetting = setting != static_cast<int>(DVBRIDGE::HdrAsSdr::NEVER) &&
                           DVBRIDGE::HdrAsSdrFor(setting, dolbyVision, pq, hlg);
    const bool sdr = S::AsSdr(choice, display);
    if (!m_stereo3dChoiceTold.exchange(true))
    {
      std::string key;
      {
        std::unique_lock lock(m_stereo3dHdrLock);
        key = m_stereo3dHdrKey;
      }
      CLog::Log(LOGINFO,
                "3D video: this {} 3D video goes out {}, as chosen for 3D video "
                "(videoscreen.hades3dcolour: {}{}){}",
                dolbyVision ? "Dolby Vision"
                : hlg       ? "HLG"
                            : "PQ (HDR10 or HDR10+)",
                sdr ? "as SDR, without HDR signalling" : "as HDR", S::ChoiceName(choice),
                choice == S::Choice::AUTOMATIC
                    ? StringUtils::Format(
                          ", on the display {}: {}", key.empty() ? std::string("not known") : key,
                          S::AutomaticWhy(key.empty() ? S::HdrIn3D::NOT_CHECKED : display))
                    : std::string(),
                sdr != bySetting ? ", not as \"Play HDR videos as SDR\" says" : "");
      // (once a display, where the check has not been made there: how to make it)
      if (sdr && S::TellsOfCheck(choice, display, m_stereo3dHdrTold.load()) && !key.empty())
      {
        m_stereo3dHdrTold = true;
        CLog::Log(LOGINFO, "3D video: the user is told once of the check of HDR in 3D for {}", key);
        CGUIDialogKaiToast::QueueNotification(
            CGUIDialogKaiToast::Info, CGUIUtils::GetHadesString(62871, 54930),
            CGUIUtils::GetHadesString(62872, 54931), 12000, false);
        KeepStereo3DHdrTold();
      }
    }
    return sdr;
  }
  if (setting == static_cast<int>(DVBRIDGE::HdrAsSdr::NEVER))
    return false;
  if (!DVBRIDGE::HdrAsSdrFor(setting, picture.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION, pq,
                             hlg))
    return false;
  if (!m_hdrAsSdrTold.exchange(true))
    CLog::Log(LOGINFO,
              "HDR output: this {} video goes out as SDR, without HDR signalling, as the user "
              "chose (videoscreen.hadeshdrassdr: {}), on an output that takes HDR; its picture "
              "is mapped to SDR as on a display without HDR: by the bridge with the tone mapping "
              "\"Reference (BT.2390)\" (to the display that videoscreen.hadesdvsdrtarget says), by "
              "Kodi with its own methods",
              hlg ? "HLG" : "PQ (HDR10 or HDR10+)",
              setting == static_cast<int>(DVBRIDGE::HdrAsSdr::HLG) ? "HLG videos"
                                                                   : "HLG, HDR10 and HDR10+ videos");
  return true;
}

bool CWinSystemGbmGLESContext::PlainMappingChosen(const VideoPicture& picture) const
{
  return m_renderableType == EGL_OPENGL_ES3_BIT && !m_plainDisabled && HdrAsSdr(picture);
}

HDR10_ADAPT::CState::Snapshot CWinSystemGbmGLESContext::Hdr10AdaptDecide(const VideoPicture& picture,
                                                                         bool& peakSet)
{
  namespace A = HDR10_ADAPT;
  A::CState::Snapshot s;
  const auto settings = SettingsNow();
  const int mode = settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESHDR10ADAPT)
                       ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESHDR10ADAPT)
                       : 0;
  // (Hades 3.0: a display being measured in HDR10, by the only way in which Hades corrects it: Measure())
  const bool measuring = m_measuringHdr;
  s.mode = mode == 1 || measuring ? A::Mode::ALWAYS : mode == 2 ? A::Mode::AUTOMATIC : A::Mode::OFF;
  {
    A::Picture p;
    p.pq = picture.color_transfer == AVCOL_TRC_SMPTE2084;
    p.bt2020 = picture.color_primaries == AVCOL_PRI_BT2020;
    p.ncl = picture.color_space == AVCOL_SPC_BT2020_NCL;
    p.interlaced = (picture.iFlags & DVP_FLAG_INTERLACED) != 0;
    p.stereo = KODI::UTILS::STEREO3D::IsStereo(picture.stereoMode);
    p.mdl = picture.hasDisplayMetadata && picture.displayMetadata.has_luminance &&
                    picture.displayMetadata.max_luminance.den
                ? av_q2d(picture.displayMetadata.max_luminance)
                : 0.0;
    p.maxCll = picture.hasLightMetadata ? picture.lightMetadata.MaxCLL : 0.0;
    A::Display d;
    d.hdr10Output = m_dvConvertDisplay && m_renderableType == EGL_OPENGL_ES3_BIT;
    // (the peak set for the mapping to the display where that is on, else the EDID's)
    const bool mapSet = settings &&
                        settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10MAP) &&
                        settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10MAP) != 0 &&
                        settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10PEAK);
    d.peakSet = mapSet;
    d.peak = mapSet ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10PEAK)
                    : DisplayHdrPeak();
    if (measuring && !A::Usable(d.peak))
      d.peak = 1000.0;
    peakSet = d.peakSet;
    s.decision = A::Decide(s.mode, p, d);
  }
  return s;
}

void CWinSystemGbmGLESContext::Hdr10AdaptTell(const HDR10_ADAPT::CState::Snapshot& s, bool peakSet,
                                              bool hdr10Plus) const
{
  namespace A = HDR10_ADAPT;
  // (told where there is something to say: not with the setting off, nor for a video that is not
  // HDR10)
  if (s.decision.verdict == A::Verdict::OFF || s.decision.verdict == A::Verdict::NOT_HDR10)
    return;
  CLog::Log(LOGINFO,
            "DVBridge: HDR10 adapted to the display ({}, videoscreen.hadeshdr10adapt): {}; the "
            "video's peak {} ({}), the display's {} ({}){}",
            s.mode == A::Mode::ALWAYS ? "always" : "automatic", A::Why(s.decision.verdict),
            s.decision.sourcePeak > 0 ? StringUtils::Format("{:.0f} cd/m2", s.decision.sourcePeak)
                                      : std::string("not given"),
            s.decision.fromMaxCll ? "its MaxCLL" : "its mastering display",
            A::Usable(s.decision.displayPeak)
                ? StringUtils::Format("{:.0f} cd/m2", s.decision.displayPeak)
                : std::string("not given"),
            peakSet ? "set for the mapping to the display" : "of its EDID",
            hdr10Plus && s.decision.verdict == A::Verdict::ADAPTED
                ? "; its HDR10+ metadata are not sent with the mapped picture"
                : "");
}

bool CWinSystemGbmGLESContext::Hdr10AdaptWanted(const VideoPicture& picture)
{
  // (a picture of Dolby Vision is never asked this: it goes its own way, native or reconstructed)
  if (picture.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
    return false;
  // Hades: nor one that goes out as SDR by the user's choice (HdrAsSdr()): it has no HDR10 output to
  // be adapted to
  if (HdrAsSdr(picture))
    return false;
  // Hades: decided once a video: the first caller decides in local and publishes it, one that comes
  // meanwhile uses its own (HDR10_ADAPT::CState; the second independent review of 1.0 RC6)
  bool peakSet = false, published = false;
  const HDR10_ADAPT::CState::Snapshot s =
      m_hdr10Adapt.Get([&] { return Hdr10AdaptDecide(picture, peakSet); }, &published);
  if (published)
    Hdr10AdaptTell(s, peakSet, picture.hdr10PlusVsif.has_value());
  return s.decision.verdict == HDR10_ADAPT::Verdict::ADAPTED && !m_plainDisabled &&
         m_dvConvertDisplay;
}

namespace
{
//! Hades: the black of the display for a picture mapped to it as HDR10 (videoscreen.hadesdvhdr10black), within
//! what the mapping takes (dvbridge_hdr10_mapping::black: 0 to 0.5 here, as the setting); 0 without it
template<typename Settings>
float Hdr10MappingBlack(const Settings& settings)
{
  const double black =
      settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10BLACK)
          ? settings->GetNumber(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10BLACK)
          : 0.0;
  return std::isfinite(black) ? static_cast<float>(std::clamp(black, 0.0, 0.5)) : 0.0f;
}

//! ... for the log
std::string BlackText(float black)
{
  return black > 0.0f
             ? StringUtils::Format("the black of the source lifted to the display's, {:.4f} cd/m2 "
                                   "(the black level lift of BT.2390)",
                                   black)
             : std::string("the black of the source kept");
}

//! Hades: the EOTF of an SDR target, for the log
std::string SdrEotfText(const dvbridge_hdr10_mapping& m)
{
  if (m.gamma != 0.0f)
    return StringUtils::Format("a pure {:.1f} power as its EOTF", m.gamma);
  return m.gamma22 ? "a pure 2.2 power as its EOTF" : "the BT.1886 EOTF";
}
} // namespace

dvbridge_hdr10_mapping CWinSystemGbmGLESContext::TakeHdr10AdaptMapping(const VideoPicture& picture)
{
  // (the decision of this video, as Hdr10AdaptWanted() takes it)
  bool peakSet = false, published = false;
  const HDR10_ADAPT::CState::Snapshot s =
      m_hdr10Adapt.Get([&] { return Hdr10AdaptDecide(picture, peakSet); }, &published);
  if (published)
    Hdr10AdaptTell(s, peakSet, picture.hdr10PlusVsif.has_value());
  // Hades: made as the picture profile of the video gives its settings or, saved, with the settings saved (the
  // video analyser's comparison where the profile changed it: m_dvConvertWithout); kept, for a profile chosen
  // while the video plays (ProfileMappingsReread())
  const auto kept = std::make_shared<VideoPicture>();
  kept->SetParams(picture);
  MakeMapping make =
      [this, kept, peak = static_cast<float>(s.decision.displayPeak)](bool saved, bool* profiled)
  {
    const VideoPicture& picture = *kept;
    const auto settings = SettingsNow();
    dvbridge_hdr10_mapping mapping{};
    mapping.enabled = true;
    mapping.target = DVBRIDGE_HDR10_TARGET_HDR10;
    mapping.peak = peak;
    mapping.gamut = DVBRIDGE_HDR10_GAMUT_BT2020;
    mapping.curve = DVBRIDGE_HDR10_CURVE_BT2390;
    // (the gamut and the curve of the mapping to the display where that is on: the same display)
    if (settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10MAP) &&
        settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10MAP) != 0)
    {
      if (settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10GAMUT))
        switch (settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10GAMUT))
        {
          case 0: mapping.gamut = DVBRIDGE_HDR10_GAMUT_BT2020; break;
          case 2: mapping.gamut = DVBRIDGE_HDR10_GAMUT_BT709; break;
          default: mapping.gamut = DVBRIDGE_HDR10_GAMUT_P3_D65; break;
        }
      // (Hades: a picture of HDR10, HDR10+ or HLG: the automatic curve is BT.2390, as before)
      // (or as the picture profile of the video gives it)
      if (settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10CURVE))
        mapping.curve = dvbridge_hdr10_curve_of_setting(
            ProfileInt(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10CURVE,
                       saved ? KODI::SETTINGS::PROFILES::SETTINGS_SAVED : ProfileVideoOf(picture),
                       DVBRIDGE_HDR10_CURVE_SETTING_AUTO, profiled),
            false);
      // Hades: and its black (videoscreen.hadesdvhdr10black)
      mapping.black = Hdr10MappingBlack(settings);
    }
    if (picture.hasDisplayMetadata && picture.displayMetadata.has_primaries)
    {
      const auto& d = picture.displayMetadata;
      const AVRational xy[8] = {d.display_primaries[0][0], d.display_primaries[0][1],
                                d.display_primaries[1][0], d.display_primaries[1][1],
                                d.display_primaries[2][0], d.display_primaries[2][1],
                                d.white_point[0],          d.white_point[1]};
      mapping.source_known = true;
      for (int i = 0; i < 8; ++i)
        mapping.source_xy[i] = xy[i].den ? static_cast<float>(av_q2d(xy[i])) : 0.0f;
      if (!dvbridge_hdr10_mapping_valid(&mapping))
      {
        mapping.source_known = false;
        std::fill(std::begin(mapping.source_xy), std::end(mapping.source_xy), 0.0f);
      }
    }
    // Hades: and the trades of its mapping that the user asked for, none of them the most faithful
    SceneTrades(mapping, saved ? KODI::SETTINGS::PROFILES::SETTINGS_SAVED : DVBRIDGE::VideoNumber(), profiled);
    // Hades (3.0): and the shape of its curve and the display's own colours, as the user set them by hand
    KODI::WINDOWING::GBM::BY_HAND::Into(
        mapping, saved ? KODI::SETTINGS::PROFILES::SETTINGS_SAVED : ProfileVideoOf(picture), profiled);
    if (!dvbridge_hdr10_mapping_valid(&mapping))
      mapping = dvbridge_hdr10_mapping{};
    return mapping;
  };
  bool profiled = false;
  const dvbridge_hdr10_mapping mapping = make(false, &profiled);
  m_dvConvertWithout.profiled = profiled;
  m_dvConvertWithout.mapping = profiled ? make(true, nullptr) : dvbridge_hdr10_mapping{};
  // (Hades: an HDR10+ picture is guided by its HDR10+ metadata, picture by picture: dvbridge_plain::hdr10plus)
  if (mapping.enabled)
    CLog::Log(LOGINFO,
              "DVBridge: an {} picture is adapted to the display: to {:.0f} cd/m2 and {}, with the "
              "{} curve, guided by {}; the colours of the source within {}; {}",
              picture.hdr10PlusDynamic ? "HDR10+" : "HDR10", mapping.peak, KODI::WINDOWING::GBM::BY_HAND::GamutText(mapping),
              dvbridge_hdr10_curve_name(mapping.curve),
              picture.hdr10PlusDynamic
                  ? "its HDR10+ metadata scene by scene (by its own tone curve where it carries one "
                    "that can be used, the next lines say)"
                  : "the stream's HDR10 metadata",
              mapping.source_known ? "the gamut of its mastering display"
                                   : "BT.2020 (its mastering display is not known)",
              BlackText(mapping.black));
  HandTell("the mapping to the display", mapping);
  m_dvConvertMapping = mapping;
  m_dvConvertMake = std::move(make);
  m_dvConvertMappingSet = true;
  m_dvConvertMappingPlain = true;
  m_curveFromPlayer = false;
  return mapping;
}

void CWinSystemGbmGLESContext::Hdr10AdaptTimerMark(bool begin,
                                                    bool adapted,
                                                    bool upscaled,
                                                    bool extras)
{
  if (!m_hdr10AdaptTimersMade)
  {
    m_hdr10AdaptTimersMade = true;
    if (IsExtSupported("GL_EXT_disjoint_timer_query"))
    {
      if (!m_glGenQueriesEXT)
        m_glGenQueriesEXT =
            reinterpret_cast<PFNGLGENQUERIESEXTPROC>(eglGetProcAddress("glGenQueriesEXT"));
      if (!m_glDeleteQueriesEXT)
        m_glDeleteQueriesEXT =
            reinterpret_cast<PFNGLDELETEQUERIESEXTPROC>(eglGetProcAddress("glDeleteQueriesEXT"));
      if (!m_glQueryCounterEXT)
        m_glQueryCounterEXT =
            reinterpret_cast<PFNGLQUERYCOUNTEREXTPROC>(eglGetProcAddress("glQueryCounterEXT"));
      if (!m_glGetQueryObjectuivEXT)
        m_glGetQueryObjectuivEXT = reinterpret_cast<PFNGLGETQUERYOBJECTUIVEXTPROC>(
            eglGetProcAddress("glGetQueryObjectuivEXT"));
      if (!m_glGetQueryObjectui64vEXT)
        m_glGetQueryObjectui64vEXT = reinterpret_cast<PFNGLGETQUERYOBJECTUI64VEXTPROC>(
            eglGetProcAddress("glGetQueryObjectui64vEXT"));
    }
    if (m_glGenQueriesEXT && m_glDeleteQueriesEXT && m_glQueryCounterEXT &&
        m_glGetQueryObjectuivEXT && m_glGetQueryObjectui64vEXT && GpuTimestampBits() > 0)
      for (auto& timer : m_hdr10AdaptTimers)
      {
        m_glGenQueriesEXT(1, &timer.begin);
        m_glGenQueriesEXT(1, &timer.end);
      }
    m_gpuDisjoint.Join(m_hdr10AdaptDisjoint);
  }
  auto& timer = m_hdr10AdaptTimers[m_hdr10AdaptTimerIndex];
  if (!timer.begin || !timer.end)
    return;
  if (begin)
  {
    if (timer.pending)
      return; // (its result is not back yet: this picture is not timed)
    m_glQueryCounterEXT(timer.begin, GL_TIMESTAMP_EXT);
    timer.begun = true;
    timer.adapted = adapted;
    timer.upscaled = upscaled;
    timer.extras = extras ? m_bridgeExtras.Generation() : 0;
  }
  else if (timer.begun)
  {
    m_glQueryCounterEXT(timer.end, GL_TIMESTAMP_EXT);
    timer.begun = false;
    timer.pending = true;
    m_hdr10AdaptTimerIndex = (m_hdr10AdaptTimerIndex + 1) % m_hdr10AdaptTimers.size();
  }
}

void CWinSystemGbmGLESContext::UpscaleTimed(double ms, double periodMs)
{
  m_upscaleStats.Add(ms, periodMs);
  // Hades: ... and, by fewer of them, for a higher clock of the GPU that is being tried
  if (!m_upscalePace.Add(ms, periodMs))
    return;
  const auto& p = m_upscalePace;
  ClockFirst(GPUPOWER::PaceReport::From::UPSCALER, false, p.Average() >= KODI::UPSCALER::LIMIT * periodMs,
             p.Late(), p.Average());
  m_upscalePace.Next();
}

void CWinSystemGbmGLESContext::Hdr10AdaptTimerCollect()
{
  if (!m_glGetQueryObjectuivEXT || !m_hdr10AdaptTimers[0].begin)
    return;
  // A disjoint result may still be unavailable. Forget its owners now and
  // leave the query in flight until the driver says it is ready.
  if (GpuDisjointLost(m_hdr10AdaptDisjoint))
    for (auto& timer : m_hdr10AdaptTimers)
      if (timer.pending)
      {
        timer.adapted = timer.upscaled = false;
        timer.extras = 0;
      }
  // Hades: ... and those of the passes of the bridge (libplacebo leaves this state to Kodi)
  ConversionTimesDisjoint();
  const double period = DVRefreshPeriodMs();
  // The writer advances only after ending a query. The pending slots are
  // contiguous, so start at the oldest one and stop at the first gap.
  while (m_hdr10AdaptTimers[m_hdr10AdaptTimerRead].pending)
  {
    auto& timer = m_hdr10AdaptTimers[m_hdr10AdaptTimerRead];
    GLuint available = 0;
    m_glGetQueryObjectuivEXT(timer.end, GL_QUERY_RESULT_AVAILABLE_EXT, &available);
    if (!available)
      break;
    timer.pending = false;
    m_hdr10AdaptTimerRead = (m_hdr10AdaptTimerRead + 1) % m_hdr10AdaptTimers.size();
    if (!timer.upscaled && !timer.adapted && !timer.extras)
      continue;
    GLuint64 start = 0, finish = 0;
    m_glGetQueryObjectui64vEXT(timer.begin, GL_QUERY_RESULT_EXT, &start);
    m_glGetQueryObjectui64vEXT(timer.end, GL_QUERY_RESULT_EXT, &finish);
    if (finish <= start)
      continue;
    const double ms = static_cast<double>(finish - start) / 1e6;
    if (timer.upscaled)
      UpscaleTimed(ms, period);
    if (timer.adapted)
      m_hdr10AdaptStats.Add(ms, period);
    // Hades: ... and to what the picture has besides, where that is still what is measured
    if (timer.extras && timer.extras == m_bridgeExtras.Generation())
      if (const auto extra = m_bridgeExtras.Timed(ms, period))
      {
        const auto& w = m_bridgeExtras.Decided();
        BridgeExtraTaken(*extra,
                         StringUtils::Format("{} of {} pictures took too much of a refresh of {:.1f} ms: {:.1f} ms of "
                                             "GPU time on average, {:.1f} at most",
                                             w.over, w.frames, w.periodMs, w.averageMs, w.maxMs));
      }
  }
}

void CWinSystemGbmGLESContext::PictureExtrasStart()
{
  m_bridgeExtras.AskBefore(ClockBefore(GPUPOWER::PaceReport::From::EXTRAS));
  m_bridgeExtras.Start(GpuTimestampBits() > 0 ? KODI::PICTURE_EXTRAS::CMeter::Measure::GPU_TIME
                                              : KODI::PICTURE_EXTRAS::CMeter::Measure::NONE);
  m_bridgeExtrasSerial = 0;
  m_pictureTold = {};
  if (m_handColourOut.exchange(false))
    m_handChanges.fetch_add(1, std::memory_order_relaxed);
}

bool CWinSystemGbmGLESContext::BridgeExtras(bool bands,
                                             bool lowered,
                                             KODI::PICTURE_EXTRAS::Primaries primaries,
                                             bool colour)
{
  using KODI::PICTURE_EXTRAS::Extra;
  const float strength =
      lowered || m_bridgeExtras.Out(Extra::SHARPNESS) ? 0.0f : m_bridgeSharpness;
  // (3.0: the colour that the user gave the film goes last, after the upscaler too)
  m_bridgeExtras.Has(bands && !m_bridgeExtras.Out(Extra::BANDS), strength > 0.0f,
                     colour && HandColour() && !m_bridgeExtras.Out(Extra::COLOUR) &&
                         m_upscaleMethod.load(std::memory_order_relaxed) == 0);
  m_dvConvertBridge->SetSharpness(strength, KODI::PICTURE_EXTRAS::Luma(primaries));
  // (the edges of the chroma go with the first of them that is taken back: they cost the least)
  m_dvConvertBridge->SetChromaEdges(m_bridgeChromaEdges && !m_bridgeExtras.Out(Extra::BANDS) &&
                                    !m_bridgeExtras.Out(Extra::SHARPNESS));
  return m_bridgeExtras.Any();
}

bool CWinSystemGbmGLESContext::BridgeExtrasNew(unsigned int serial)
{
  // (one shown again costs its copy alone, and says nothing of what a picture takes)
  if (serial != 0 && serial == m_bridgeExtrasSerial)
    return false;
  m_bridgeExtrasSerial = serial;
  return true;
}

void CWinSystemGbmGLESContext::BridgeExtraTaken(KODI::PICTURE_EXTRAS::Extra extra,
                                                 const std::string& why)
{
  CLog::Log(LOGINFO, "Picture: the graphics do not keep up: {} for the rest of this video ({})",
            extra == KODI::PICTURE_EXTRAS::Extra::BANDS       ? "its bands are not smoothed"
            : extra == KODI::PICTURE_EXTRAS::Extra::SHARPNESS ? "it is not sharpened"
                                                              : "it goes without the colour set by hand",
            why);
  if (extra == KODI::PICTURE_EXTRAS::Extra::COLOUR)
    HandColourTooSlow();
}

void CWinSystemGbmGLESContext::HandColourTooSlow()
{
  m_handColourOut = true;
  m_handChanges.fetch_add(1, std::memory_order_relaxed);
}

bool CWinSystemGbmGLESContext::SdrLinkDropsTo8()
{
  const auto now = std::chrono::steady_clock::now();
  if (now - m_sdrLinkAsked >= std::chrono::seconds(1))
  {
    m_sdrLinkAsked = now;
    const std::string driver = m_DRM ? m_DRM->DriverName() : std::string();
    m_sdrLink8 = (driver == "i915" || driver == "xe") && OutputSaid(false).link.bpc == 8;
  }
  return m_sdrLink8;
}

void CWinSystemGbmGLESContext::Hdr10AdaptStatsLog(
    bool end, std::chrono::steady_clock::time_point now)
{
  auto& s = m_hdr10AdaptStats;
  if (!end && now - s.start < std::chrono::seconds(10))
    return;
  if (s.mapped || s.kept || s.notMapped)
    CLog::Log(LOGINFO,
              "DVBridge: HDR10 adapted to the display, {}: {} pictures mapped, {} shown again in place "
              "of one that could not be, {} not drawn; GPU time {} (refresh period {:.1f} ms)",
              end ? "at the end" : "last 10 s", s.mapped, s.kept, s.notMapped,
              s.timed ? StringUtils::Format("{:.1f} ms on average, {:.1f} at most, of {} timed",
                                            s.gpuSumMs / s.timed, s.gpuMaxMs, s.timed)
                      : "not timed (" + GpuTimerAbsence() + ")",
              DVRefreshPeriodMs());
  s = {};
  s.start = now;
}

void DVBRIDGE::PlainMappingFailed(const char* reason)
{
  if (auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem()))
    window->DisablePlainMapping(reason);
}

void CWinSystemGbmGLESContext::DVConversionNewVideo()
{
  // Hades: (a new video: what the player information says of the menus is of this one)
  if (!m_dvMenus)
    m_dvMenusVideo = 0;
  // The display as Kodi's own HDR output takes it, which is the output the picture goes through:
  // by the setting, and by what Kodi read of the display when it started (that is not read again
  // for a video; only what the display says of Dolby Vision is).
  m_dvConvertDisplay = m_renderableType == EGL_OPENGL_ES3_BIT && IsHDRDisplaySettingEnabled() &&
                       GetDisplayHDRCapabilities().SupportsHDR10();
  // Hades: ... and where that output is no HDR10 one, it is an SDR one, which a picture whose base
  // layer is no picture by itself is mapped to (and one whose base layer is HDR10, with the tone
  // mapping method of a reference display; the same bridge, OpenGL ES 3 too)
  m_dvConvertSdr = m_renderableType == EGL_OPENGL_ES3_BIT && !m_dvConvertDisplay;
  m_dvConvertDisabled = false;
  m_dvConvertWithheld = false;
  m_dvConvertHdr10Refused = false;
  m_plainDisabled = false;
  // Hades: "Play HDR videos as SDR" (videoscreen.hadeshdrassdr) as it is now, for this video: only
  // where Kodi's HDR output is on and the display takes HDR. Elsewhere every HDR video goes out as
  // SDR anyway, and nothing changes there.
  {
    const auto settings = SettingsNow();
    const int asSdr =
        settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESHDRASSDR)
            ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESHDRASSDR)
            : static_cast<int>(DVBRIDGE::HdrAsSdr::NEVER);
    // Hades: ... and whether the user can choose SDR for an HDR video (OutputChoice::SDR), by the
    // same: Kodi's HDR output is on and the display takes HDR
    const bool hdrOutputOn = IsHDRDisplaySettingEnabled();
    m_hdrOutputOn = hdrOutputOn;
    m_hdrAsSdr = asSdr != static_cast<int>(DVBRIDGE::HdrAsSdr::NEVER) && hdrOutputOn
                     ? asSdr
                     : static_cast<int>(DVBRIDGE::HdrAsSdr::NEVER);
    m_hdrAsSdrTold = false;
    // Hades: ... and the choice for 3D video, as it is now, for this video (KODI::UTILS::STEREO3D)
    m_stereo3dChoice = Stereo3DChoiceSetting();
    m_stereo3dChoiceTold = false;
    // Hades: ... and what Check this setup found of HDR in 3D on this display (STEREO3D::HdrIn3D)
    LoadStereo3DHdr();
    NoteStereoVideo("", "");
  }
  // Hades: HDR10 adapted to the display is decided again for each video
  m_hdr10Adapt.Reset();
  // Hades: the upscaler of the new video is told by its renderer (TakeUpscaler()); what failed in the
  // last one is tried again, and its last line said again
  m_upscaleMethod = 0;
  m_upscaleNative = false;
  m_upscaleDisabled = false;
  m_upscaleTold.clear();
  m_upscaleRequested = false;
  m_upscaleSmall = false;
  m_conversionCopied = false;
  m_curveFromPlayer = false;
  // Hades: and HDR10 mapped by its own scene, as the setting is now (render thread: SceneMeasureReady())
  {
    const auto settings = SettingsNow();
    m_sceneWanted = settings &&
                    settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESHDR10SCENES) &&
                    settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESHDR10SCENES);
    // ... and the trades of its mapping that the user asked for, none of them the most faithful (SceneTrades())
    const auto intOf = [&settings](const char* id)
    { return settings && settings->GetSetting(id) ? settings->GetInt(id) : 0; };
    const int brightness = intOf(CSettings::SETTING_VIDEOSCREEN_HADESHDR10BRIGHTNESS);
    const int highlights = intOf(CSettings::SETTING_VIDEOSCREEN_HADESHDR10HIGHLIGHTS);
    const bool specks = BoolSetting(settings, CSettings::SETTING_VIDEOSCREEN_HADESHDR10SPECKS, false);
    m_sceneBrightness = brightness;
    m_sceneHighlights = highlights;
    m_sceneSpecks = specks;
    if (brightness != 0 || highlights != 0 || specks)
    {
      static const char* const brightnessNames[] = {"as mastered", "highlights first", "+1/3 stop",
                                                    "+2/3 stop", "+1 stop"};
      static const char* const highlightNames[] = {"off", "low", "medium", "high"};
      CLog::Log(LOGINFO,
                "DVBridge: HDR10 mapped by Hades with trades the user asked for, none of them the most "
                "faithful: brightness {} (videoscreen.hadeshdr10brightness), highlight detail {} "
                "(videoscreen.hadeshdr10highlights), the brightest specks of each picture {} "
                "(videoscreen.hadeshdr10specks)",
                brightness >= 0 && brightness < 5 ? brightnessNames[brightness] : "as mastered",
                highlights >= 0 && highlights < 4 ? highlightNames[highlights] : "off",
                specks ? "left out of the scene's brightest" : "counted");
    }
    m_sceneRestart = true;
  }
  // Hades: the depth of the output is asked again in each video
  ResetOutputDepth();
  // Hades: and Dolby Vision sent as HDR10+ starts again (render thread: DVConversionHDR10Plus()),
  // as for the start of a video
  m_dvPlusChoiceRestart = false;
  m_dvPlusRestart = true;
}

namespace
{
// Hades: why HDR leaves at 8 bits, for the player information: "setting" where 8-bit RGB is chosen
// for HDR where RGB would be 8 bits (videoscreen.hadeshdr420, SetHDR()), "link" otherwise (the
// link to the display carries no more in this mode)
std::string HDRShallowWhy()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  return settings && settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESHDR420) == 1 ? "setting"
                                                                                         : "link";
}
} // namespace

void CWinSystemGbmGLESContext::DeepRgbAsk()
{
  namespace DR = KODI::WINDOWING::GBM::DEEP_RGB;
  m_deepRgbAsked = true;
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  DR::Facts facts;
  facts.setting = settings && settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESHDRRGB12);
  // (nothing to say, and nothing asked of the kernel, while the setting is off)
  if (!facts.setting)
  {
    DeepRgbFollow(false, DR::WhyText(DR::Why::SETTING));
    return;
  }
  const std::string driver = m_DRM ? m_DRM->DriverName() : std::string();
  facts.driver = driver;
  facts.reviewedCore = SupportsHdr10TunnelChoice();
  // (a parameter that cannot be read counts as on: the display core is then not known)
  const auto dce = KODI::WINDOWING::GBM::OUTPUT_CHECK::ParameterNow("amdgpu.dvbridge_dce");
  facts.dceRequested = !dce || (*dce != "N" && *dce != "0");
  facts.gles = m_renderableType != EGL_OPENGL_BIT;
  facts.hdr = true;
  facts.dv = NativeDVOutputInUse() || m_dvSignalling;
  facts.tunnel = Hdr10TunnelOwnsOutput();
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const drmModeModeInfo* mode = drm ? drm->GetSelectedMode() : nullptr;
  facts.framePacked = m_ownFramePacked || (mode && (mode->flags & DRM_MODE_FLAG_3D_MASK) ==
                                                       DRM_MODE_FLAG_3D_FRAME_PACKING);
  facts.videoBits = m_videoBits;
  std::string linkFormat;
  {
    std::unique_lock lock(m_outLinkLock);
    linkFormat = m_outLink.format;
    facts.linkBpc = m_outLink.bpc;
  }
  facts.linkFormat = linkFormat;
  const DR::Why why = DR::Decide(facts);
  if (why == DR::Why::USE)
  {
    DeepRgbFollow(true, "");
    return;
  }
  CLog::Log(LOGINFO,
            "HDR output: \"HDR as RGB at 12 bits\" is on, and not used for this video: {} "
            "(the window's buffer of 10 bits stays)",
            DR::WhyText(why));
  DeepRgbFollow(false, DR::WhyText(why));
}

void CWinSystemGbmGLESContext::LinkDitherDecide(bool hdrOut)
{
  namespace LD = KODI::WINDOWING::GBM::LINK_DITHER;
  LD::Facts facts;
  const std::string driver = m_DRM ? m_DRM->DriverName() : std::string();
  facts.driver = driver;
  facts.hdr = hdrOut;
  // (the outputs that carry what was drawn bit for bit: native Dolby Vision, Standard or
  // Low-Latency, and HDR over the tunnel)
  facts.dv = NativeDVOutputInUse() || m_dvSignalling;
  facts.tunnel = Hdr10TunnelOwnsOutput();
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const drmModeModeInfo* mode = drm ? drm->GetSelectedMode() : nullptr;
  facts.framePacked = m_ownFramePacked || (mode && (mode->flags & DRM_MODE_FLAG_3D_MASK) ==
                                                       DRM_MODE_FLAG_3D_FRAME_PACKING);
  // (what the kernel said the link carries, with the last answer: nothing once the output changed,
  // ResetOutputDepth())
  std::string linkFormat;
  {
    std::unique_lock lock(m_outLinkLock);
    linkFormat = m_outLink.format;
    facts.linkBpc = m_outLink.bpc;
  }
  facts.linkFormat = linkFormat;
  const LD::Why why = LD::Decide(facts);
  m_linkDither = why == LD::Why::USE;
  // a line where it starts, and where it stops
  const int was = std::exchange(m_linkDitherWhy, static_cast<int>(why));
  if (was == static_cast<int>(why))
    return;
  if (why == LD::Why::USE)
    CLog::Log(LOGINFO, "HDR output: {} (LinkDither.h)", LD::WhyText(why));
  else if (was == static_cast<int>(LD::Why::USE))
    CLog::Log(LOGINFO, "HDR output: Kodi no longer dithers HDR into 8 bits: {}", LD::WhyText(why));
}

void CWinSystemGbmGLESContext::ResetOutputDepth()
{
  m_deepRgbAsked = false;
  m_outDepth = DVDepth::UNKNOWN;
  m_outNvidiaBpc = 0;
  // (Hades: nothing made by the parameters is known on the output until it is asked again)
  m_hdrOnOutput = HDR_MORE_BITS::Made::NOTHING;
  m_hdrLockArmed = false;
  std::unique_lock lock(m_outLinkLock);
  m_outLink = {};
}

void CWinSystemGbmGLESContext::WholeMultipleMeasured(const drmModeModeInfo* mode,
                                                     unsigned int bpc,
                                                     const char* how)
{
  // (HDR10 only: what the multiples are asked about. A Dolby Vision picture rebuilt as HDR10 goes
  // out as HDR10, with the same signalling.)
  if (!mode || m_outDepthEotf != KODI::UTILS::Eotf::PQ)
    return;
  RememberHdrDepth(*mode, bpc, how);
  if (bpc >= 10)
    return;
  // Where this mode was kept for the video as a whole-number multiple of its frame rate, and the
  // link carries fewer than 10 bits in it after all, the mode is chosen again, without the
  // multiple (the answer is now known for it)
  auto& gfx = GetGfxContext();
  if (CResolutionUtils::WholeMultipleKept() == RES_INVALID ||
      CResolutionUtils::WholeMultipleKept() != gfx.GetVideoResolution())
    return;
  CLog::Log(LOGWARNING,
            "[WHITELIST] Hades: {}x{} was kept as a whole-number multiple of the frame rate, and "
            "HDR10 goes out at {} bits in it ({}): the display mode is chosen again",
            mode->hdisplay, mode->vdisplay, bpc, how);
  CResolutionUtils::ForgetWholeMultipleKept();
  if (const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>())
    player->TriggerUpdateResolution();
}

void CWinSystemGbmGLESContext::ProbeHdr10DepthAhead()
{
  using namespace KODI::WINDOWING;
  // (a look every two seconds at most: the settings are read with it)
  const int64_t now = SteadyNowNs();
  if (now - m_hdrAheadCheckedNs < 2'000'000'000LL)
    return;
  m_hdrAheadCheckedNs = now;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm ? drm->GetConnector() : nullptr;
  const drmModeModeInfo* mode = drm ? drm->GetSelectedMode() : nullptr;
  const char* const guard = "DVBRIDGE_HDR10_DEEP_COLOR";
  // Only i915 and amdgpu have the guard; nvidia-drm says the depth only once HDR10 is on
  // (ProbeOutputDepth()). The mode must be the one on the output.
  if (!connector || !mode || !drm->SelectedModeOnOutput() || !connector->SupportsProperty(guard) ||
      !connector->SupportsProperty(DVBRIDGE::LINK::PROPERTY) ||
      !connector->SupportsProperty("HDR_OUTPUT_METADATA") ||
      !connector->SupportsProperty("Colorspace") || NativeDVOutputInUse())
    return;
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings || !settings->GetBool(WHOLE_MULTIPLE_SETTING) ||
      settings->GetList(CSettings::SETTING_VIDEOSCREEN_WHITELIST).empty())
    return;
  // (the GUI alone: nothing plays, nothing is being set up for a video)
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (player && player->IsPlaying())
    return;
  const auto key =
      HdrDepthKey(mode->clock, mode->hdisplay, mode->vdisplay, mode->htotal, mode->vtotal,
                  mode->flags);
  if (key.edid == 0 || (m_hdrAheadTried && *m_hdrAheadTried == key) || HdrDepthRemembered(*mode))
    return;
  m_hdrAheadTried = key;

  // The configuration that HDR10 would have in this mode (SetHDR(), SetColorimetry(),
  // QueueLinkDepth()): static metadata with the PQ EOTF (their values do not change the depth),
  // BT.2020 RGB, the depth Kodi sets for HDR where it sets one, the choice of HDR in YCbCr 4:2:0,
  // and the guard. TEST_ONLY: nothing goes to the display.
  hdr_output_metadata metadata{};
  metadata.metadata_type = KODI::UTILS::HDMI_STATIC_METADATA_TYPE1;
  metadata.hdmi_metadata_type1.eotf = static_cast<uint8_t>(KODI::UTILS::Eotf::PQ);
  metadata.hdmi_metadata_type1.metadata_type = KODI::UTILS::HDMI_STATIC_METADATA_TYPE1;
  // BT.2020 and D65 in units of 0.00002, 1000 and 0.005 cd/m2
  const uint16_t primaries[3][2] = {{35400, 14600}, {8500, 39850}, {6550, 2300}};
  for (int i = 0; i < 3; i++)
  {
    metadata.hdmi_metadata_type1.display_primaries[i].x = primaries[i][0];
    metadata.hdmi_metadata_type1.display_primaries[i].y = primaries[i][1];
  }
  metadata.hdmi_metadata_type1.white_point.x = 15635;
  metadata.hdmi_metadata_type1.white_point.y = 16450;
  metadata.hdmi_metadata_type1.max_display_mastering_luminance = 1000;
  metadata.hdmi_metadata_type1.min_display_mastering_luminance = 50;
  metadata.hdmi_metadata_type1.max_cll = 1000;
  metadata.hdmi_metadata_type1.max_fall = 400;
  CDRMPropertyBlob blob(drm->GetFileDescriptor(), &metadata, sizeof(metadata));
  const auto colorspace = connector->GetPropertyEnumValue("Colorspace", "BT2020_RGB");
  const std::string where = StringUtils::Format(
      "{}x{} @ {:.3f} Hz", mode->hdisplay, mode->vdisplay,
      mode->htotal && mode->vtotal
          ? mode->clock * 1000.0 / (static_cast<double>(mode->htotal) * mode->vtotal)
          : 0.0);
  if (!blob.IsValid() || !colorspace)
  {
    CLog::Log(LOGINFO, "HDR output: the depth of HDR10 in {} could not be asked before a video "
                       "(no blob, or no BT2020_RGB): not known",
              where);
    return;
  }
  std::vector<std::pair<const char*, uint64_t>> properties{
      {"HDR_OUTPUT_METADATA", blob.Get()}, {"Colorspace", *colorspace}, {guard, 1}};
  if (m_linkDepth.managed)
    properties.emplace_back("max bpc", LinkDepthWanted(m_linkDepth, LinkContent::HDR,
                                                       m_hdrDepthChoice ? key.hdrDepth : 0));
  if (connector->SupportsProperty(DVBRIDGE::LINK::HDR_YCBCR420))
  {
    // (as SetHDR() sets it for a video)
    const char* const name = DVBRIDGE::LINK::Hdr420Value(
        key.hdr420, false,
        connector->GetPropertyEnumValue(DVBRIDGE::LINK::HDR_YCBCR420, "converter").has_value());
    if (const auto value = connector->GetPropertyEnumValue(DVBRIDGE::LINK::HDR_YCBCR420, name))
      properties.emplace_back(DVBRIDGE::LINK::HDR_YCBCR420, *value);
  }
  const auto test = drm->TestConnectorProperties(properties);
  DVBRIDGE::LINK::Format link;
  if (test != CDRMAtomic::PropertyTest::UNSUPPORTED)
  {
    if (const auto value = connector->ReadPropertyValue(DVBRIDGE::LINK::PROPERTY); value && *value)
      link = DVBRIDGE::LINK::Parse(
          connector->GetPropertyBitmaskNames(DVBRIDGE::LINK::PROPERTY, *value));
  }
  const auto refused =
      test == CDRMAtomic::PropertyTest::REFUSED ? drm->ReadRefused() : std::vector<std::string>{};
  const bool shallow = DVBRIDGE::REFUSED::Has(refused, DVBRIDGE::REFUSED::HDR10_DEPTH);
  if (link.Known() && (test == CDRMAtomic::PropertyTest::ACCEPTED || shallow))
  {
    RememberHdrDepth(*mode, link.bpc,
                     "a TEST_ONLY commit of HDR10 before the video (DVBRIDGE_HDR10_DEEP_COLOR, "
                     "DVBRIDGE_LINK_FORMAT)");
    CLog::Log(LOGINFO,
              "HDR output: HDR10 in {} would go out as {} at {} bits, as the driver answers a "
              "TEST_ONLY commit of it (for the whole-number multiples of the frame rate)",
              where, DVBRIDGE::LINK::DisplayName(link.format), link.bpc);
  }
  else
    CLog::Log(LOGINFO,
              "HDR output: the depth of HDR10 in {} is not known before a video: the driver {} the "
              "TEST_ONLY commit of it{}",
              where,
              test == CDRMAtomic::PropertyTest::ACCEPTED ? "took"
              : test == CDRMAtomic::PropertyTest::REFUSED ? "refused"
                                                          : "could not be asked",
              link.Known() ? "" : " and said no format");
}

void CWinSystemGbmGLESContext::ProbeOutputDepth()
{
  // Asked once the HDR signalling is on the output: the guard acts only then. It is waited for a
  // few seconds of swaps (the commit that carries it can be refused and made again).
  constexpr unsigned int WAITS = 240;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm ? drm->GetConnector() : nullptr;
  const char* const guard = "DVBRIDGE_HDR10_DEEP_COLOR";
  // What leaves: a Dolby Vision picture rebuilt as HDR10 while one is drawn that way, HDR otherwise
  const bool converting = m_dvConvertBridge != nullptr;
  const char* const prefix = converting ? "DVBridge" : "HDR output";
  const char* what = m_outDepthEotf == KODI::UTILS::Eotf::HLG ? "HLG" : "HDR10";
  if (converting)
    what = "Dolby Vision rebuilt as HDR10";
  // Hades: nvidia-drm says the depth at which NVKMS drives the connector (NV_OUTPUT_BPC,
  // nvidia-open-kernel-modules-9013), set with each commit that sets the head again, as the one
  // that brings the HDR signalling does there. That depth exactly; the format is not said.
  if (connector && connector->SupportsProperty("NV_OUTPUT_BPC"))
  {
    const auto hdr = connector->ReadPropertyValue("HDR_OUTPUT_METADATA");
    const auto bpc =
        hdr && *hdr ? connector->ReadPropertyValue("NV_OUTPUT_BPC") : std::optional<uint64_t>{};
    if (!bpc || !*bpc)
    {
      if (++m_outDepthWaits >= WAITS)
      {
        m_outDepth = DVDepth::UNANSWERED;
        CLog::Log(LOGINFO, "{}: the depth of {} is not known: the driver did not say it", prefix,
                  what);
      }
      return;
    }
    m_outDepthWaits = 0;
    m_outNvidiaBpc = static_cast<unsigned int>(*bpc);
    m_outDepth = *bpc >= 10 ? DVDepth::DEEP : DVDepth::EIGHT;
    // Hades: the format that NVKMS drives it in (NV_OUTPUT_LINK), and whether the parameters of
    // nvidia-modeset made it, for the look at the display that follows (HdrMoreBits.h)
    const auto outputLink = connector->SupportsProperty("NV_OUTPUT_LINK")
                                ? connector->ReadPropertyValue("NV_OUTPUT_LINK")
                                : std::optional<uint64_t>{};
    HdrMoreBitsWentOut(outputLink, static_cast<unsigned int>(*bpc));
    const auto linkFormat = HOTPLUG_RELINK::FormatOf(outputLink);
    const std::string inFormat =
        linkFormat == HOTPLUG_RELINK::Format::YCBCR422   ? ", YCbCr 4:2:2,"
        : linkFormat == HOTPLUG_RELINK::Format::YCBCR444 ? ", YCbCr 4:4:4,"
        : linkFormat == HOTPLUG_RELINK::Format::YCBCR420 ? ", YCbCr 4:2:0,"
        : linkFormat == HOTPLUG_RELINK::Format::RGB      ? " in RGB"
                                                         : "";
    const auto* mode = drm->GetSelectedMode();
    WholeMultipleMeasured(mode, static_cast<unsigned int>(*bpc),
                          "measured with HDR10 on the output (NV_OUTPUT_BPC)");
    const std::string where =
        mode ? StringUtils::Format("{}x{} @ {:.3f} Hz", mode->hdisplay, mode->vdisplay,
                                   mode->htotal && mode->vtotal
                                       ? mode->clock * 1000.0 /
                                             (static_cast<double>(mode->htotal) * mode->vtotal)
                                       : 0.0)
             : std::string("this mode");
    if (*bpc >= 10)
      CLog::Log(LOGINFO, "{}: {} goes out at {} bits{} in {}, as the driver says (NV_OUTPUT_BPC{})",
                prefix, what, *bpc, inFormat, where, inFormat.empty() ? "" : ", NV_OUTPUT_LINK");
    else if (m_linkHeldForHdr)
      CLog::Log(LOGINFO,
                "{}: {} goes out at {} bits in {}, as the driver says (NV_OUTPUT_BPC), as the "
                "setting \"HDR output depth\" asks",
                prefix, what, *bpc, where);
    else
      CLog::Log(LOGWARNING,
                "{}: {} goes out at {} bits in {}, as the driver says (NV_OUTPUT_BPC): it chose no "
                "more for this display and mode (over HDMI: a display without deep colour, a "
                "graphics card without 10 bits over HDMI and a display without 12, or a mode that "
                "does not fit at more); it plays as it would without this question",
                prefix, what, *bpc, where);
    return;
  }
  if (!connector || !connector->SupportsProperty(guard))
  {
    m_outDepth = DVDepth::UNANSWERED;
    return;
  }
  const auto hdr = connector->ReadPropertyValue("HDR_OUTPUT_METADATA");
  if (!hdr || !*hdr)
  {
    if (++m_outDepthWaits >= WAITS)
    {
      m_outDepth = DVDepth::UNANSWERED;
      CLog::Log(LOGINFO, "{}: the depth of {} is not known: the output has no HDR signalling to ask "
                         "about",
                prefix, what);
    }
    return;
  }
  m_outDepthWaits = 0;
  const auto* mode = drm->GetSelectedMode();
  const std::string where =
      mode ? StringUtils::Format("{}x{} @ {:.3f} Hz", mode->hdisplay, mode->vdisplay,
                                 mode->htotal && mode->vtotal
                                     ? mode->clock * 1000.0 /
                                           (static_cast<double>(mode->htotal) * mode->vtotal)
                                     : 0.0)
           : std::string("this mode");
  const auto test = drm->TestConnectorProperty(guard, 1);
  // The answer of the guard (DVBRIDGE_LINK_FORMAT): what the configuration it checked sends, also
  // when it refused it. A driver that has the guard without it says the depth of HDR10 only, by
  // refusing it below 10 bits or not.
  DVBRIDGE::LINK::Format link;
  if (test != CDRMAtomic::PropertyTest::UNSUPPORTED &&
      connector->SupportsProperty(DVBRIDGE::LINK::PROPERTY))
  {
    if (const auto value = connector->ReadPropertyValue(DVBRIDGE::LINK::PROPERTY); value && *value)
      link = DVBRIDGE::LINK::Parse(
          connector->GetPropertyBitmaskNames(DVBRIDGE::LINK::PROPERTY, *value));
  }
  const auto refused =
      test == CDRMAtomic::PropertyTest::REFUSED ? drm->ReadRefused() : std::vector<std::string>{};
  const bool shallow = DVBRIDGE::REFUSED::Has(refused, DVBRIDGE::REFUSED::HDR10_DEPTH);
  // (8 bits by the user's choice of RGB for it, SetHDR(), or because the link carries no more)
  const char* const why =
      HDRShallowWhy() == "setting"
          ? "\"8-bit RGB\" is chosen for \"HDR where RGB would be 8-bit\" (System > HDR, expert "
            "level)"
          : "the link to the display carries no more in this mode (the kernel log says why: "
            "\"DVBRIDGE refused: hdr10-depth\", for HDR10)";
  if (link.Known() && (test == CDRMAtomic::PropertyTest::ACCEPTED || shallow))
  {
    m_outDepth = link.bpc >= 10 ? DVDepth::DEEP : DVDepth::EIGHT;
    WholeMultipleMeasured(mode, link.bpc,
                          "measured with HDR10 on the output (DVBRIDGE_HDR10_DEEP_COLOR, "
                          "DVBRIDGE_LINK_FORMAT)");
    {
      std::unique_lock lock(m_outLinkLock);
      m_outLink = link;
    }
    if (link.bpc >= 10)
      CLog::Log(LOGINFO, "{}: {} goes out as {} at {} bits in {}", prefix, what,
                DVBRIDGE::LINK::DisplayName(link.format), link.bpc, where);
    else
      CLog::Log(LOGWARNING,
                "{}: {} goes out as {} at {} bits in {}: {}; it plays as it would without this "
                "question",
                prefix, what, DVBRIDGE::LINK::DisplayName(link.format), link.bpc, where, why);
  }
  else if (test == CDRMAtomic::PropertyTest::ACCEPTED && m_outDepthEotf == KODI::UTILS::Eotf::PQ)
  {
    m_outDepth = DVDepth::DEEP;
    CLog::Log(LOGINFO, "{}: {} goes out at 10 bits or more in {}", prefix, what, where);
  }
  else if (shallow)
  {
    m_outDepth = DVDepth::EIGHT;
    CLog::Log(LOGWARNING,
              "{}: {} goes out at 8 bits in {}: {}; it plays as it would without this question",
              prefix, what, where, why);
  }
  else
  {
    m_outDepth = DVDepth::UNANSWERED;
    if (test != CDRMAtomic::PropertyTest::UNSUPPORTED)
      CLog::Log(LOGINFO,
                "{}: the depth of {} is not known: the driver did not answer the question{}",
                prefix, what,
                refused.empty()
                    ? std::string()
                    : " (it refused it for: " + DVBRIDGE::REFUSED::Join(refused) + ")");
  }
  PublishDVInfo(true);
}

void CWinSystemGbmGLESContext::DisableDVConversion(const char* reason,
                                                   DVBRIDGE::ConversionGiveUpCause cause)
{
  // Hades: a base layer that is no picture by itself (profile 5, 10 and 20 with compatibility 0) or
  // whose kind is not known is never played as Kodi plays it, in false colours: the bridge stays,
  // the renderer draws nothing of the base layer, and the video stops, once (ConversionGivenUpOf()),
  // saying why in the line and in the notification (DVBRIDGE::ConversionGiveUpCause)
  const int profile = g_dvStreamProfile;
  const int compatibility = g_dvStreamCompatibility;
  if (DVBRIDGE::ConversionGivenUpOf(profile, compatibility) == DVBRIDGE::ConversionGivenUp::STOPPED)
  {
    if (!m_dvConvertWithheld.exchange(true))
    {
      CLog::Log(LOGERROR,
                "DVBridge: Dolby Vision is not reconstructed in this video: {} ({}); its base "
                "layer is no picture by itself (profile {}, base layer compatibility {}): it is "
                "not played as Kodi plays it, in the wrong colours; the video stops, its place "
                "kept",
                DVBRIDGE::ConversionGiveUpCauseText(cause), reason, profile, compatibility);
      const DVBRIDGE::ConversionStoppedText text = DVBRIDGE::ConversionStoppedTextOf(cause);
      CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Error, "Dolby Vision",
                                            CGUIUtils::GetHadesString(text.kodi, text.estuary),
                                            15000);
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_MEDIA_STOP);
    }
    return;
  }
  if (!m_dvConvertDisabled.exchange(true))
    CLog::Log(LOGWARNING,
              "DVBridge: Dolby Vision is not reconstructed (for output as HDR10, or mapped to SDR) "
              "in this video ({}); it plays as Kodi plays it",
              reason);
}

void CWinSystemGbmGLESContext::RefuseDVConversionHdr10(const char* reason)
{
  // (rebuilt for SDR only where the bridge can map to SDR: OpenGL ES 3, as DVConversionToSdrChosen())
  if (m_renderableType != EGL_OPENGL_ES3_BIT || m_dvConvertDisabled)
  {
    DisableDVConversion(reason, DVBRIDGE::ConversionGiveUpCause::OUTPUT);
    return;
  }
  if (!m_dvConvertHdr10Refused.exchange(true))
    CLog::Log(LOGWARNING,
              "DVBridge: the output did not take HDR10 for a Dolby Vision picture rebuilt for it "
              "({}): from the next pictures on, it is rebuilt and mapped to SDR, which goes out, "
              "where its stream can be (a base layer that is no picture by itself always); a "
              "choice of the output for the video tries HDR10 again",
              reason);
}

void CWinSystemGbmGLESContext::DVConversionChoiceChanged()
{
  m_dvPlusChoiceRestart = true; // (first: a restart seen is then one of a choice)
  m_dvPlusRestart = true;
  // Hades: a choice of the user is a new attempt: what failed in this video is tried again with it
  // (it fails closed again if it fails again)
  const bool convert = m_dvConvertDisabled.exchange(false);
  const bool hdr10 = m_dvConvertHdr10Refused.exchange(false);
  const bool plain = m_plainDisabled.exchange(false);
  if (convert || hdr10 || plain)
    CLog::Log(LOGINFO, "DVBridge: with the output chosen for the video, {} tried again",
              convert && plain ? "the reconstruction and the mapping of HDR pictures are"
              : convert        ? "the reconstruction is"
              : hdr10          ? "the reconstruction for HDR10 is"
                               : "the mapping of HDR pictures is");
}

void CWinSystemGbmGLESContext::DisablePlainMapping(const char* reason)
{
  if (!m_plainDisabled.exchange(true))
    CLog::Log(LOGWARNING,
              "DVBridge: the HDR picture is not mapped by the bridge in this video ({}); {}", reason,
              m_dvConvertDisplay ? "it goes out as HDR10 as the video is, and the display maps it"
                                 : "Kodi's own tone mapping (Hable) draws it");
}

void CWinSystemGbmGLESContext::DiscardConvertedPicture()
{
  m_conversionCopied = false;
  m_dvPlusCopied.reset();
  if (m_dvConvertBridge)
    m_dvConvertBridge->DiscardConvertedPicture();
}

void CWinSystemGbmGLESContext::EndDVConversion()
{
  // Hades: the fidelity step-down of the conversion: what was found stays, the windows and the flips begin again
  // with the next video, and the settings are read again; its timers given back
  m_convStep.Restart();
  m_convStepRead = false;
  m_convStepDrawn = {};
  ConvTimersFree();
  // Hades: asked again for the next picture drawn that way
  ResetOutputDepth();
  DVPlusEnd();
  // Hades: HDR10 adapted to the display: what was left of the line of every 10 s, and its timers
  // given back (made again by the next picture drawn so)
  Hdr10AdaptStatsLog(true);
  if (m_glDeleteQueriesEXT)
    for (auto& timer : m_hdr10AdaptTimers)
      if (timer.begin)
      {
        m_glDeleteQueriesEXT(1, &timer.begin);
        m_glDeleteQueriesEXT(1, &timer.end);
      }
  m_hdr10AdaptTimers = {};
  m_hdr10AdaptTimerIndex = 0;
  m_hdr10AdaptTimerRead = 0;
  m_hdr10AdaptTimersMade = false;
  if (!m_dvConvertBridge)
    return;
  // Hades: what is left of the window of the GPU time of its passes
  ConversionPassTimes(true);
  m_convPasses.clear();
  m_convPassesStart = {};
  m_convPassesAt = {};
  m_dvConvertBridge->LogConversion();
  m_dvConvertBridge.reset();
  // Hades: (GPUPOWER, as at the end of native output)
  if (m_gpuPower)
    m_gpuPower->VideoEnded();
  m_dvConvertShown = {};
  m_conversionCopied = false;
  PublishDVInfo(true);
}

// Hades: Dolby Vision sent as HDR10+ (videoscreen.hadesdvashdr10plus, dvbridge_dvplus.h). A picture
// rebuilt for output as HDR10 goes out with HDR10+ dynamic metadata measured from it: its samples
// are taken on the GPU once it is drawn (DVPlusMeasure(), from RenderDVConversion()) and read back
// without waiting, a frame or more later. The metadata are decided when the picture has been
// copied successfully (DVConversionHDR10Plus()), per scene of the stream's Dolby Vision
// metadata, from the pictures of its scene measured by then. Off where the display does not declare
// HDR10+ or its driver cannot send it, and where the picture is mapped to the display: the metadata
// describe the picture as it was mastered, which the display maps.
void CWinSystemGbmGLESContext::DVPlusFree::operator()(dvbridge_dvplus* m) const
{
  dvbridge_dvplus_destroy(m);
}

void CWinSystemGbmGLESContext::DVPlusFree::operator()(dvbridge_dvplus_gl* g) const
{
  dvbridge_dvplus_gl_destroy(g);
}

void CWinSystemGbmGLESContext::DVPlusFree::operator()(dvbridge_dvplus_picture* p) const
{
  std::free(p);
}

bool CWinSystemGbmGLESContext::DVPlusPossible() const
{
  // (Hades: a display of any application version of HDR10+: HDR10PlusOutputVersion())
  return Hdr10PlusSettingOn(SettingsNow()) && HDR10PlusOutputVersion() >= 0;
}

bool CWinSystemGbmGLESContext::ConversionOfWindow(const CDVBridgeGLES::Layer& layer,
                                                  const dvbridge_view& view,
                                                  int shiftX,
                                                  int shiftY) const
{
  return layer.stereo == 0 && m_stereoRole == KODI::UTILS::STEREO3D::Role::NONE && shiftX == 0 && shiftY == 0 &&
         DVBRIDGE::DrawnAtOnceExact(view.src_x0, view.src_y0, view.src_x1, view.src_y1, view.dst_width,
                                    view.dst_height);
}

bool CWinSystemGbmGLESContext::DVPlusMeasures() const
{
  if (m_dvConvertMapping.target == DVBRIDGE_HDR10_TARGET_SDR)
    return false;
  if (m_dvPlusOn >= 0 && !m_dvPlusRestart.load())
    return m_dvPlusOn == 1;
  // (the first picture of a video, before DVConversionHDR10Plus() decides it: the same decision)
  return DVBRIDGE::RebuiltHdr10PlusSent(DVBRIDGE::RebuiltHdr10PlusOf(
      DVBRIDGE::GetOutputChoice(), Hdr10PlusSettingOn(SettingsNow()), HDR10PlusOutputVersion() >= 0,
      m_dvConvertMapping.enabled));
}

void CWinSystemGbmGLESContext::DVPlusEnd()
{
  if (m_dvPlus && m_dvPlusOn == 1)
  {
    dvbridge_dvplus_counts c{};
    dvbridge_dvplus_get_counts(m_dvPlus.get(), &c);
    CLog::Log(LOGINFO,
              "DVBridge: Dolby Vision sent as HDR10+: {} pictures went out with HDR10+ metadata "
              "measured from their scene and {} without (nothing of the video measured yet, or no "
              "measurement for {} pictures); {} scenes, {} changes of the metadata within a scene; "
              "{} pictures measured, {} measurements dropped (of a scene that had ended)",
              c.sent, c.unsent, dvbridge_dvplus_default_params.lost, c.scenes, c.changes,
              c.measured, c.dropped);
  }
  m_dvPlus.reset();
  m_dvPlusCopied.reset();
  if (m_dvPlusGl)
    dvbridge_dvplus_gl_reset(m_dvPlusGl.get());
  m_dvPlusOn = -1;
  m_dvPlusMeasuredPts = DVD_NOPTS_VALUE;
  m_dvPlusFrames = 0;
  m_dvPlusStartPts = DVD_NOPTS_VALUE;
  m_dvPlusStartsWaited = m_dvPlusStartsLate = m_dvPlusStartsNoTime = 0;
  m_dvPlusStartsModeChange = 0;
  m_dvPlusStartsByVBlank = m_dvPlusStartsByFlip = 0;
  m_dvPlusStartsTooClose = 0;
  m_dvPlusNoVBlankTold = false;
  m_dvPlusClock.Lost();
  m_dvPlusSending = false;
  m_dvPlusModeStartDone = false;
  m_dvPlusProvisional.reset();
  m_dvPlusProvisionalFrames = 0;
}

void CWinSystemGbmGLESContext::DVPlusMidVideo(bool wasSending, bool sends)
{
  if (wasSending == sends)
    return;
  if (!sends)
  {
    // (linux-9954 and nvidia-open-kernel-modules-9050: i915, xe and NVKMS keep the CTA VIC that
    // HDR10+ put in the AVI InfoFrame until the next change of mode; amdgpu changes nothing else)
    CLog::Log(LOGINFO,
              "DVBridge: HDR10+ ends in the middle of the video (the output chosen for it): "
              "the next frame goes out without the HDR10+ InfoFrame, as HDR10; the mode "
              "and the HDR signalling stay as they are");
    return;
  }
  std::string what;
  switch (HDR10PlusStartMidVideo(what))
  {
    case CDVPlusModeStart::MidVideo::MODE_AGAIN:
      CLog::Log(
          LOGINFO,
          "DVBridge: HDR10+ starts in the middle of the video (the output chosen for it): {} "
          "takes HDR10+ only in a commit of the mode, so the next commit sets the mode again, "
          "with the HDR signalling of the video and the first HDR10+ picture, as the start of "
          "a video does; the display may take a moment, as at a change of mode. Where the "
          "driver refuses it, the video goes on as HDR10, and the log says so",
          what);
      break;
    case CDVPlusModeStart::MidVideo::AVI_CHANGES:
      CLog::Log(LOGINFO,
                "DVBridge: HDR10+ starts in the middle of the video (the output chosen for it): "
                "nvidia-drm ({}) names this mode by its HDMI VIC, so the flip that starts HDR10+ "
                "puts the CTA VIC of the same format in the AVI InfoFrame; the display may take a "
                "moment at that change, the picture is the same",
                what);
      break;
    case CDVPlusModeStart::MidVideo::CTA_VIC_KEPT:
      CLog::Log(LOGINFO,
                "DVBridge: HDR10+ starts again in the middle of the video (the output chosen for "
                "it), with a flip: the AVI InfoFrame names this mode by its CTA VIC already ({}: "
                "HDR10+ went out at it, and no mode was set since), so nothing else changes",
                what);
      break;
    case CDVPlusModeStart::MidVideo::FLIP:
      CLog::Log(LOGINFO,
                "DVBridge: HDR10+ starts in the middle of the video (the output chosen for it), "
                "with a flip: the driver ({}) takes it without a change of mode",
                what.empty() ? "no mode known" : what);
      break;
  }
}

int64_t CWinSystemGbmGLESContext::DVPlusPeriodNs() const
{
  const auto* mode = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
  return mode && mode->clock && mode->htotal && mode->vtotal
             ? static_cast<int64_t>(1e9 * mode->htotal * mode->vtotal / (mode->clock * 1000.0))
             : 0;
}

std::string CWinSystemGbmGLESContext::DVPlusValues(const dvbridge_dvplus_stats& stats) const
{
  // (Hades: what goes out, for the log: in version 1 the places of 5 and 10 % carry
  // DistributionY99 and DistributionY100nit, dvbridge_dvplus.h)
  std::string values = StringUtils::Format("maxRGB average {:.1f} and 99.98 % {:.1f} cd/m2",
                                           stats.average / 10.0, stats.percentiles[8] / 10.0);
  if (HDR10PlusOutputVersion() > 0)
    values += StringUtils::Format(", DistributionY99 {:.1f} cd/m2, DistributionY100nit {} %",
                                  stats.y99 / 10.0, stats.y100nit);
  return values;
}

void CWinSystemGbmGLESContext::DVPlusCollect()
{
  // the samples that the GPU has finished, into the scenes of their pictures
  dvbridge_dvplus_gl_collect(
      m_dvPlusGl.get(),
      [](double measured, const uint16_t* codes, const uint16_t* luminance, size_t count,
         void* context)
      {
        auto* self = static_cast<CWinSystemGbmGLESContext*>(context);
        dvbridge_dvplus_picture* picture = self->m_dvPlusPicture.get();
        std::memset(picture, 0, sizeof(*picture));
        picture->pts = measured;
        dvbridge_dvplus_picture_add(self->m_dvPlus.get(), picture, codes, luminance, count);
        dvbridge_dvplus_measured(self->m_dvPlus.get(), picture);
      },
      this);
}

int64_t CWinSystemGbmGLESContext::DVPlusLastVBlankNs() const
{
  // Hades: the time of the last vblank of the CRTC of the output: CRTC_GET_SEQUENCE by its id first, the
  // legacy vblank ioctl (relative 0, by its index, as WaitDVBridgeVBlank() asks it) where that fails
  // (CDVPlusVBlank); what failed is kept for the log. nvidia-drm has neither with its defaults.
  static_assert(CDVPlusVBlank::RELATIVE == DRM_VBLANK_RELATIVE &&
                    CDVPlusVBlank::HIGH_CRTC_SHIFT == DRM_VBLANK_HIGH_CRTC_SHIFT &&
                    CDVPlusVBlank::HIGH_CRTC_MASK == DRM_VBLANK_HIGH_CRTC_MASK,
                "the bits of the legacy vblank request are libdrm's");
  const CDRMCrtc* crtc = m_DRM ? m_DRM->GetCrtc() : nullptr;
  if (!crtc)
  {
    m_dvPlusVBlankSeqError = m_dvPlusVBlankLegacyError = ENODEV;
    return 0;
  }
  const int fd = m_DRM->GetFileDescriptor();
  CDVPlusVBlank::Errors errors;
  const int64_t ns = CDVPlusVBlank::Last(
      [fd](uint32_t id, uint64_t* sequence, uint64_t* time)
      { return drmCrtcGetSequence(fd, id, sequence, time) == 0 ? 0 : (errno ? errno : EINVAL); },
      [fd](uint32_t type, long* sec, long* usec)
      {
        drmVBlank vblank{};
        vblank.request.type = static_cast<drmVBlankSeqType>(type);
        vblank.request.sequence = 0;
        if (drmWaitVBlank(fd, &vblank) != 0)
          return errno ? errno : EINVAL;
        *sec = vblank.reply.tval_sec;
        *usec = vblank.reply.tval_usec;
        return 0;
      },
      crtc->GetCrtcId(), crtc->GetOffset(), &errors);
  m_dvPlusVBlankSeqError = errors.sequence;
  m_dvPlusVBlankLegacyError = errors.legacy;
  return ns;
}

std::optional<std::array<uint8_t, 27>> CWinSystemGbmGLESContext::DVConversionHDR10Plus(
    double pts, const CDVMetadataBuffer& metadata)
{
  bool wasSending = false;
  bool byChoice = false;
  if (m_dvPlusRestart.exchange(false))
  {
    // (Hades: what was sent is forgotten by DVPlusEnd(): the player information is told)
    wasSending = m_dvPlusSending;
    byChoice = m_dvPlusChoiceRestart.exchange(false);
    DVPlusEnd();
    if (wasSending)
      PublishDVInfo(true);
  }
  if (m_dvPlusOn < 0)
  {
    // decided once a video, with its first picture drawn this way, and again when the user chooses
    // another output for it (DVConversionChoiceChanged()). Hades: the output chosen for the video
    // stands for the setting (DVBRIDGE::RebuiltHdr10PlusOf()); the log says which one goes out, and
    // who decided it
    m_dvPlusOn = 0;
    const DVBRIDGE::OutputChoice choice = DVBRIDGE::GetOutputChoice();
    const DVBRIDGE::RebuiltHdr10Plus verdict =
        DVBRIDGE::RebuiltHdr10PlusOf(choice, Hdr10PlusSettingOn(SettingsNow()),
                                     HDR10PlusOutputVersion() >= 0, m_dvConvertMapping.enabled);
    const std::string said = DVBRIDGE::RebuiltHdr10PlusText(verdict, choice);
    if (!DVBRIDGE::RebuiltHdr10PlusSent(verdict))
      CLog::Log(LOGINFO, "DVBridge: Dolby Vision rebuilt as HDR10 goes out {}", said);
    else
    {
      m_dvPlus.reset(dvbridge_dvplus_create(nullptr));
      // (Hades: in version 1 its places of 5 and 10 % carry DistributionY99 and
      // DistributionY100nit, whose moves count as those of what is sent: dvbridge_dvplus.h)
      dvbridge_dvplus_set_version(m_dvPlus.get(), std::max(HDR10PlusOutputVersion(), 0));
      if (!m_dvPlusGl)
        m_dvPlusGl.reset(dvbridge_dvplus_gl_create());
      if (!m_dvPlusPicture)
        m_dvPlusPicture.reset(
            static_cast<dvbridge_dvplus_picture*>(std::calloc(1, sizeof(dvbridge_dvplus_picture))));
      if (!m_dvPlus || !m_dvPlusGl || !m_dvPlusPicture)
        CLog::Log(
            LOGINFO,
            "DVBridge: Dolby Vision rebuilt as HDR10 is not sent as HDR10+ in this video: its "
            "measurement on the GPU could not be set up; it goes out as HDR10 (else it would "
            "have gone out {})",
            said);
      else
      {
        m_dvPlusOn = 1;
        CLog::Log(LOGINFO,
                  "DVBridge: Dolby Vision rebuilt as HDR10 goes out {}: dynamic metadata "
                  "measured from the rebuilt picture, per scene of its Dolby Vision metadata "
                  "(application version {}, the one the display declares; the luminance "
                  "parameters, {}; no tone mapping curve, no targeted display luminance)",
                  said, std::max(HDR10PlusOutputVersion(), 0),
                  HDR10PlusOutputVersion() > 0
                      ? "the percentiles of maxRGB measured, and in the places of 5 and 10 % "
                        "DistributionY99 and DistributionY100nit measured in luminance"
                      : "every percentile of maxRGB measured");
      }
    }
    // Hades: in the middle of a video, HDR10+ that starts or ends by the choice of the user
    if (byChoice)
      DVPlusMidVideo(wasSending, m_dvPlusOn == 1);
  }
  if (m_dvPlusOn != 1 || pts == DVD_NOPTS_VALUE)
  {
    if (m_dvPlusSending.exchange(false))
      PublishDVInfo(true);
    return std::nullopt;
  }
  DVPlusCollect();
  dvbridge_dvplus_rpu rpu{};
  dvbridge_dvplus_rpu_of(metadata.Data(), metadata.Size(), &rpu);
  dvbridge_dvplus_stats stats{};
  bool refresh = false;
  const bool send = dvbridge_dvplus_present(m_dvPlus.get(), pts, &rpu, &stats, &refresh);
  // (the first picture of a scene waits for its own measurement once it is drawn, where it can)
  m_dvPlusStartPts = refresh ? pts : DVD_NOPTS_VALUE;
  if (++m_dvPlusFrames % 240 == 0)
  {
    dvbridge_dvplus_counts c{};
    dvbridge_dvplus_get_counts(m_dvPlus.get(), &c);
    CLog::Log(LOGINFO,
              "DVBridge: Dolby Vision sent as HDR10+: so far {} pictures with HDR10+ and {} without, "
              "{} scenes ({} first pictures with their own measurement, {} timed by the vblank "
              "and {} by the last flip; {} not measured by the next refresh, {} too close to it "
              "to wait, {} with nothing to time it by, {} while the output changed mode), {} "
              "changes within a scene, {} pictures measured, {} dropped; now {}",
              c.sent, c.unsent, c.scenes, m_dvPlusStartsWaited, m_dvPlusStartsByVBlank,
              m_dvPlusStartsByFlip, m_dvPlusStartsLate, m_dvPlusStartsTooClose,
              m_dvPlusStartsNoTime, m_dvPlusStartsModeChange, c.changes, c.measured, c.dropped,
              send ? DVPlusValues(stats) : std::string("nothing (the frames go out as HDR10)"));
  }
  if (!send)
  {
    // (Hades: the provisional metadata of the commit of the mode, until the first measurement)
    if (CDVPlusModeStart::KeepProvisional(m_dvPlusProvisional.has_value(), false,
                                          m_dvPlusProvisionalFrames,
                                          dvbridge_dvplus_default_params.lost))
    {
      ++m_dvPlusProvisionalFrames;
      return m_dvPlusProvisional;
    }
    m_dvPlusProvisional.reset();
    if (m_dvPlusSending.exchange(false))
      PublishDVInfo(true);
    return std::nullopt;
  }
  if (m_dvPlusProvisional)
  {
    CLog::Log(LOGINFO, "DVBridge: Dolby Vision sent as HDR10+: the first measurement replaces the "
                       "provisional metadata after {} more pictures",
              m_dvPlusProvisionalFrames);
    m_dvPlusProvisional.reset();
  }
  AVDynamicHDRPlus made{};
  // (Hades: of the application version that the display takes, 0 or 1)
  dvbridge_dvplus_metadata_version(&stats, HDR10PlusOutputVersion(), &made);
  const char* refused = nullptr;
  std::optional<std::array<uint8_t, 27>> payload = KODI::UTILS::HDR10PLUS::MakeVsif(made, &refused);
  if (!payload)
  {
    // (not with what is made, which is of the InfoFrame's own form; fail closed all the same)
    CLog::Log(LOGWARNING,
              "DVBridge: HDR10+ made from Dolby Vision cannot go in its InfoFrame ({}): the video "
              "goes on as HDR10",
              refused ? refused : "");
    m_dvPlusOn = 0;
    if (m_dvPlusSending.exchange(false))
      PublishDVInfo(true);
    return std::nullopt;
  }
  if (!m_dvPlusSending.exchange(true))
  {
    CLog::Log(LOGINFO,
              "DVBridge: Dolby Vision sent as HDR10+: the first metadata measured go out, {}",
              DVPlusValues(stats));
    PublishDVInfo(true);
  }
  return payload;
}

void CWinSystemGbmGLESContext::DVPlusMeasure(const CDVBridgeGLES::Layer& layer,
                                             const CDVMetadataBuffer& metadata)
{
  if (m_dvPlusOn != 1 || !m_dvPlusGl || !m_dvConvertBridge || layer.pts == m_dvPlusMeasuredPts)
    return;
  unsigned int texture = 0;
  int width = 0, height = 0;
  dvbridge_view place{};
  if (!m_dvConvertBridge->ConversionPicture(texture, width, height, place))
    return;
  // the film's own part of the place: the active area of its level 5 block (the bars of a film
  // coded with them are not of the film, which coded without them is shown the same way:
  // dvbridge_dvplus_area())
  const float source[4] = {place.src_x0, place.src_y0, place.src_x1, place.src_y1};
  const int at[4] = {place.dst_x, place.dst_y, place.dst_width, place.dst_height};
  int area[4];
  dvbridge_dvplus_area(metadata.Data(), metadata.Size(), layer.width, layer.height, source, at,
                       area);
  if (!dvbridge_dvplus_gl_submit(m_dvPlusGl.get(), texture, width, height, area[0], area[1],
                                 area[2], area[3], layer.pts))
    return;
  m_dvPlusMeasuredPts = layer.pts;
  // Hades: the first picture of a video in the commit of its mode, where the driver needs HDR10+
  // there (CDVPlusModeStart)
  if (DVPlusModeStart(layer, metadata))
    return;
  if (layer.pts != m_dvPlusStartPts)
    return;
  // The first picture of a scene: it went to the renderer with the metadata of the scene before.
  // It waits for its own measurement, where that comes before the next vblank (with the margin of
  // dvbridge_dvplus_wait_budget(): the commit is then made by that vblank, as without waiting), and
  // goes out with its scene's own; where it does not come by then, as it was.
  m_dvPlusStartPts = DVD_NOPTS_VALUE;
  // (the next vblank by the vblank ioctl, or where it has none, nvidia-drm with its defaults, by
  // the last flip and the period of the mode: CDVPlusClock)
  const int64_t period = DVPlusPeriodNs();
  CDVPlusClock::Source timedBy = CDVPlusClock::Source::NONE;
  const int64_t anchor = m_dvPlusClock.Anchor(DVPlusLastVBlankNs(), period, &timedBy);
  const int64_t budget =
      dvbridge_dvplus_wait_budget(SteadyNowNs(), anchor, period, DVBRIDGE_DVPLUS_WAIT_MARGIN);
  if (budget <= 0)
  {
    // Hades: while the output changes mode, the kernel keeps the vblank of its CRTC off with a
    // reference held (drm_crtc_vblank_off(); drm_vblank_get() then gives -EINVAL to both ioctls),
    // and no flip of the new mode is timed yet: the first picture of a video comes then, when its
    // mode goes out with the commit of its first frame (CModeChangeHold). That is not an output
    // whose refreshes cannot be timed, and it is counted and told as what it is.
    const auto atomic = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
    const bool modeChange =
        timedBy == CDVPlusClock::Source::NONE &&
        ((atomic && atomic->ModesetPending()) || m_dispReset ||
         (m_dvPlusFrames <= 1 && m_dvPlusVBlankSeqError == EINVAL &&
          (m_dvPlusVBlankLegacyError == EINVAL || m_dvPlusVBlankLegacyError == 0)));
    if (modeChange)
    {
      if (++m_dvPlusStartsModeChange == 1)
      {
        const CDRMCrtc* crtc = m_DRM ? m_DRM->GetCrtc() : nullptr;
        CLog::Log(LOGINFO,
                  "DVBridge: Dolby Vision sent as HDR10+: the first picture of a scene came while "
                  "the output changed mode (the vblank of CRTC {} is off during a mode set: {} by "
                  "CRTC_GET_SEQUENCE, {} by WAIT_VBLANK), so it did not wait for its own "
                  "measurement and goes out with the metadata measured before; the scenes after "
                  "it are timed as usual",
                  crtc ? crtc->GetCrtcId() : 0, strerror(m_dvPlusVBlankSeqError),
                  m_dvPlusVBlankLegacyError ? strerror(m_dvPlusVBlankLegacyError) : "not asked");
      }
      return;
    }
    // (Hades: timed, but too close to the next refresh to wait for anything; or nothing to time it by)
    ++(timedBy == CDVPlusClock::Source::NONE ? m_dvPlusStartsNoTime : m_dvPlusStartsTooClose);
    if (timedBy == CDVPlusClock::Source::NONE && !m_dvPlusNoVBlankTold)
    {
      m_dvPlusNoVBlankTold = true;
      const CDRMCrtc* crtc = m_DRM ? m_DRM->GetCrtc() : nullptr;
      CLog::Log(LOGINFO,
                "DVBridge: Dolby Vision sent as HDR10+: neither the vblanks nor the flips of the "
                "output can be timed now, so the first picture of a scene does not wait for its "
                "own measurement: it goes out with the metadata of the scene before, until a flip "
                "is timed. The vblank of CRTC {} (index {}) could not be read ({} by "
                "CRTC_GET_SEQUENCE, {} by WAIT_VBLANK), and no flip of this video was timed yet{}",
                crtc ? crtc->GetCrtcId() : 0, crtc ? crtc->GetOffset() : 0,
                strerror(m_dvPlusVBlankSeqError),
                m_dvPlusVBlankLegacyError ? strerror(m_dvPlusVBlankLegacyError) : "not asked",
                m_dvPlusVBlankSeqError == EOPNOTSUPP && m_dvPlusVBlankLegacyError == EOPNOTSUPP
                    ? " (the driver has no vblanks: nvidia-drm with its defaults)"
                    : "");
    }
    return;
  }
  if (!dvbridge_dvplus_gl_wait(m_dvPlusGl.get(), layer.pts, static_cast<uint64_t>(budget)))
  {
    ++m_dvPlusStartsLate;
    return;
  }
  DVPlusCollect();
  dvbridge_dvplus_stats stats{};
  if (!dvbridge_dvplus_present_again(m_dvPlus.get(), layer.pts, &stats))
    return;
  AVDynamicHDRPlus made{};
  dvbridge_dvplus_metadata_version(&stats, HDR10PlusOutputVersion(), &made);
  if (const auto payload = KODI::UTILS::HDR10PLUS::MakeVsif(made))
  {
    ++m_dvPlusStartsWaited;
    ++(timedBy == CDVPlusClock::Source::VBLANK ? m_dvPlusStartsByVBlank : m_dvPlusStartsByFlip);
    m_dvPlusCopied = payload;
    SetHDR10Plus(payload);
  }
}

bool CWinSystemGbmGLESContext::DVPlusModeStart(const CDVBridgeGLES::Layer& layer,
                                               const CDVMetadataBuffer& metadata)
{
  // (cheap first: the commit of the mode of the video, once a video, before anything went out)
  if (m_dvPlusModeStartDone || m_dvPlusSending || !HDR10PlusWithModeNow())
    return false;
  m_dvPlusModeStartDone = true;
  std::string driver;
  if (drmVersionPtr version = drmGetVersion(m_DRM->GetFileDescriptor()))
  {
    if (version->name)
      driver = version->name;
    drmFreeVersion(version);
  }
  const auto* mode = m_DRM->GetSelectedMode();
  const double refresh =
      mode && mode->htotal && mode->vtotal ? mode->clock * 1000.0 / (mode->htotal * mode->vtotal)
                                           : 0;
  const bool intel =
      mode && !HDR10PlusOnRequest(*m_DRM->GetConnector()) &&
      CDVPlusModeStart::NeededFor(driver, mode->hdisplay, mode->vdisplay, refresh);
  // (nvidia-drm where its driver would put the CTA VIC in the AVI InfoFrame at the first HDR10+ frame)
  const bool nvidia = HDR10PlusChangesAviAfterMode();
  if (CDVPlusModeStart::For(intel || nvidia, true, false) != CDVPlusModeStart::Then::WAIT)
    return false;
  const char* why = intel ? "takes HDR10+ in the commit of the mode only"
                          : "names the mode by its CTA VIC in the AVI InfoFrame where HDR10+ goes "
                            "out, which would otherwise change it a few frames after the mode";
  const int version = HDR10PlusOutputVersion();
  std::optional<std::array<uint8_t, 27>> measured, provisional;
  const auto start = std::chrono::steady_clock::now();
  if (dvbridge_dvplus_gl_wait(m_dvPlusGl.get(), layer.pts,
                              static_cast<uint64_t>(CDVPlusModeStart::WaitNs(DVPlusPeriodNs()))))
  {
    DVPlusCollect();
    dvbridge_dvplus_stats stats{};
    if (dvbridge_dvplus_present_again(m_dvPlus.get(), layer.pts, &stats))
    {
      AVDynamicHDRPlus made{};
      dvbridge_dvplus_metadata_version(&stats, version, &made);
      measured = KODI::UTILS::HDR10PLUS::MakeVsif(made);
    }
  }
  const double waitedMs =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  dvbridge_dvplus_stats stats{};
  if (!measured)
  {
    dvbridge_dvplus_rpu rpu{};
    if (dvbridge_dvplus_rpu_of(metadata.Data(), metadata.Size(), &rpu) &&
        dvbridge_dvplus_provisional(&rpu, &stats))
    {
      AVDynamicHDRPlus made{};
      dvbridge_dvplus_metadata_version(&stats, version, &made);
      provisional = KODI::UTILS::HDR10PLUS::MakeVsif(made);
    }
  }
  m_dvPlusStartPts = DVD_NOPTS_VALUE; // (the wait of the first picture of a scene is this one)
  switch (CDVPlusModeStart::After(measured.has_value(), provisional.has_value()))
  {
    case CDVPlusModeStart::Outcome::MEASURED:
      CLog::Log(LOGINFO,
                "DVBridge: Dolby Vision sent as HDR10+: {} at {}x{} {:.3f} Hz {}, so the first "
                "picture waited for its own measurement ({:.1f} ms) and goes out with it in the "
                "commit of the mode",
                driver, mode->hdisplay, mode->vdisplay, refresh, why, waitedMs);
      m_dvPlusCopied = measured;
      SetHDR10Plus(measured);
      break;
    case CDVPlusModeStart::Outcome::PROVISIONAL:
      CLog::Log(LOGINFO,
                "DVBridge: Dolby Vision sent as HDR10+: {} at {}x{} {:.3f} Hz {}, and the first "
                "picture was not measured in {:.1f} ms: it goes out in the commit of the mode with "
                "provisional metadata from the level 1 block of its RPU (maxRGB average {:.1f}, "
                "99.98 % {:.1f} cd/m2), until the first measurement replaces them",
                driver, mode->hdisplay, mode->vdisplay, refresh, why, waitedMs,
                stats.average / 10.0, stats.percentiles[8] / 10.0);
      m_dvPlusProvisional = provisional;
      m_dvPlusProvisionalFrames = 0;
      m_dvPlusCopied = provisional;
      SetHDR10Plus(provisional);
      break;
    case CDVPlusModeStart::Outcome::NONE:
      CLog::Log(LOGWARNING,
                "DVBridge: Dolby Vision sent as HDR10+: {} at {}x{} {:.3f} Hz {}, and the first "
                "picture was neither measured in {:.1f} ms nor has a level 1 block to make "
                "provisional metadata of: the commit of the mode goes without HDR10+ ({})",
                driver, mode->hdisplay, mode->vdisplay, refresh, why, waitedMs,
                intel ? "the driver will likely refuse it after it"
                      : "the AVI InfoFrame changes at the first HDR10+ frame after it");
      break;
  }
  return true;
}

namespace
{
bool Level1Of(const CDVMetadataBuffer& metadata, unsigned int l1[3]);

// Hades (3.0): the darkest of a picture of Dolby Vision, as its level 1 says it (PQ; under 0: it says none, or the picture is
// black), and whether it starts a scene
std::pair<float, bool> DarkestOf(const CDVMetadataBuffer& metadata)
{
  unsigned int l1[3];
  if (!Level1Of(metadata, l1) || l1[1] <= 82)
    return {-1.0f, false};
  const auto* dovi = reinterpret_cast<const AVDOVIMetadata*>(metadata.Data());
  return {static_cast<float>(l1[0]) / 4095.0f, av_dovi_get_color(dovi)->scene_refresh_flag != 0};
}
} // namespace

int CWinSystemGbmGLESContext::RenderDVConversion(const CDVBridgeGLES::Layer& layer,
                                                 const AVFrame* enhancement,
                                                 const CDVMetadataBuffer& metadata,
                                                 const CRect& source,
                                                 const CRect& dest,
                                                 unsigned int serial,
                                                 bool layerNotDecoded,
                                                 uintptr_t epoch,
                                                 bool showsBase,
                                                 bool timed)
{
  // (Hades: what this picture ran into, where it is not drawn rebuilt: DVConversionWhy())
  m_dvConvertWhy.clear();
  // Hades: a picture of a 3D video, a view at a time (RenderStereoParts()): each view is a picture of its own
  // there, without an enhancement layer (a 3D one has none); the textures of the views are let go with the
  // first picture of another video
  if (layer.stereo != 0 && m_stereoRole == KODI::UTILS::STEREO3D::Role::NONE)
    return RenderStereoParts(
        layer, source, dest, serial,
        [&](const CDVBridgeGLES::Layer& view, const CRect& from, const CRect& to)
        {
          return RenderDVConversion(view, nullptr, metadata, from, to, serial, false, epoch,
                                    showsBase);
        });
  if (layer.stereo == 0 && m_stereoRole == KODI::UTILS::STEREO3D::Role::NONE)
    StereoPartsLetGo();
  // Hades: a picture of a 2D video in a window split between the eyes, in the eye that Kodi draws
  // now (PlainPictureEye()); a view of a 3D picture is already in its eye (RenderStereoParts())
  CRect from = source;
  CRect to = dest;
  int shiftX = 0;
  int shiftY = 0;
  if (m_stereoRole == KODI::UTILS::STEREO3D::Role::NONE &&
      !PlainPictureEye(from, to, shiftX, shiftY))
    return DVBRIDGE::CONVERSION_NOT_ASKED;
  // Where the picture goes: the part of the source that Kodi shows, at the place Kodi gives it.
  const DVBRIDGE::ConversionPlace place =
      DVBRIDGE::PlaceConversion(from.x1, from.y1, from.x2, from.y2, to.x1, to.y1, to.x2, to.y2,
                                layer.width, layer.height, m_nWidth, m_nHeight);
  // (Hades: no part of the picture in the window: nothing failed, DVBRIDGE::CONVERSION_NOT_ASKED)
  if (!place.valid)
    return DVBRIDGE::CONVERSION_NOT_ASKED;
  dvbridge_view view{};
  view.src_x0 = place.srcX0;
  view.src_y0 = place.srcY0;
  view.src_x1 = place.srcX1;
  view.src_y1 = place.srcY1;
  view.dst_x = place.dstX;
  view.dst_y = place.dstY;
  view.dst_width = place.dstWidth;
  view.dst_height = place.dstHeight;

  // Only into the window, whose size and rows are known here: the framebuffer that stands for it
  // (KODI::RENDERING::OutputFramebuffer(), Kodi's own where it allocates the buffers that go out,
  // COwnScanout), not a capture's.
  GLint target = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &target);
  // (Hades: a capture's: nothing failed, DVBRIDGE::CONVERSION_NOT_ASKED)
  if (target != static_cast<GLint>(KODI::RENDERING::OutputFramebuffer()))
    return DVBRIDGE::CONVERSION_NOT_ASKED;
  if (!ConversionBridge(true))
  {
    // Hades: the bridge cannot be set up on this graphics driver (InitializeConversion(): its
    // OpenGL ES, libplacebo, its renderer or its copier): no picture of this video can be rebuilt.
    // Where its base layer is no picture by itself, the video stops now, saying so
    // (DisableDVConversion()), not after two seconds of film of nothing; where it is a picture, the
    // renderer shows it meanwhile and gives the bridge up as before
    m_dvConvertWhy = "the bridge could not be set up: " +
                     (m_dvConvertBridge ? m_dvConvertBridge->LastFailure() : std::string());
    if (DVBRIDGE::ConversionGivenUpOf(g_dvStreamProfile, g_dvStreamCompatibility) ==
        DVBRIDGE::ConversionGivenUp::STOPPED)
      DisableDVConversion(m_dvConvertWhy.c_str(), DVBRIDGE::ConversionGiveUpCause::GPU);
    return -1;
  }
  // Hades: the GPU time of its passes (ConversionPassTimes()), and the state that says whether the
  // times of the GPU are to be trusted, which no other timer reads in this way of drawing
  ConversionPassTimes(false);
  ConversionTimesDisjoint();
  // mapped to the display as the output was told when the renderer was configured (Hades: with the picture
  // profile chosen since then, from the first view of a 3D picture)
  if (KODI::UTILS::STEREO3D::TimerBegins(m_stereoRole))
    ProfileMappingsReread();
  const auto [dark, cut] = DarkestOf(metadata);
  FilmBlackSeen(layer.video, layer.pts, dark, cut);
  m_dvConvertBridge->SetConversionMapping(WithFilmBlack(m_dvConvertMapping, layer.video));
  // Hades: sharpened as it is copied, where that is asked for (not where the step-down lowered its fidelity by itself:
  // the graphics have nothing left for it)
  const bool sharpened = BridgeExtras(false, m_stereoLevel > 0 && m_convStep.Forced() < 0,
                                      ConversionPrimaries());
  // Hades: with the upscaler of the video, or none (BridgeUpscaler(): one that cannot be loaded is turned
  // off, and the picture is drawn without it; and none is left on the bridge from a video before). The
  // upscaler goes first where the GPU cannot keep up, never the fidelity of the picture: while it draws,
  // the step-down neither times these pictures nor lowers their level (a level that the settings force
  // is kept), their GPU time is the upscaler's (UpscaleStatsLog(): turned off where its pictures take
  // 85 % of a refresh or more), and the step-down begins again once it is off
  BridgeUpscaler();
  const bool upscaling = m_upscaleMethod.load(std::memory_order_relaxed) != 0;
  // Hades: kept in the form that the copy into the window needs (dvbridge_render_hdr10_store()), or made as its
  // pixels, or drawn at once into it (DVConversionWay.h): not one whose light is measured
  m_dvConvertBridge->SetConversionTarget(KODI::RENDERING::OutputFramebuffer(), UseLimitedColor(), GetOutputCodeBits(),
                                         ConversionOfWindow(layer, view, shiftX, shiftY) && !DVPlusMeasures());
  // Hades: ... and so with the sharpening, where the GPU has a timer (m_bridgeExtras)
  const bool apart = upscaling || (sharpened && GpuTimestampBits() > 0);
  if (m_convUpscaled && !apart)
    m_convStep.Restart();
  m_convUpscaled = apart;
  if (apart && KODI::UTILS::STEREO3D::TimerBegins(m_stereoRole))
    Hdr10AdaptTimerCollect();
  // Hades: at the fidelity step-down level of its format, where the GPU cannot keep up (CDVConvertStep: the level 0,
  // the faithful picture, where it keeps up); the GPU times of the pictures before it taken first
  ConvTimerCollect();
  const bool layerAsked = enhancement != nullptr && !layerNotDecoded;
  const uint64_t format = m_convLoad.Take(
      static_cast<int>(layer.width), static_cast<int>(layer.height), -1, -1, -1, -1, layerAsked);
  // (Hades: the views of a 3D picture after the first of its frame at the level of the first: KODI::UTILS::STEREO3D::Role)
  int stepLevel = KODI::UTILS::STEREO3D::TimerBegins(m_stereoRole)
                      ? ConvStepLevel(format, m_dvConvertBridge->StepLevels(layerAsked))
                      : m_stereoLevel;
  // (Hades: with the upscaler, never lowered by the step-down, above)
  if (upscaling && m_convStep.Measuring())
    stepLevel = 0;
  m_stereoLevel = stepLevel;
  m_dvConvertBridge->SetStepLevel(stepLevel);
  // Hades: the 3D LUT of the display for what the picture goes out as (DisplayLut.h): mapped to SDR, the LUT for SDR;
  // mapped to the display as HDR10, the LUT for HDR; HDR10 not mapped (the display maps it), none
  m_dvConvertBridge->SetLuts(LutFor(ConversionLutOutput(), ConversionSdrGamut(), layer.video), LutHalf());
  // (Hades: the views of a 3D picture timed together, from the first to the last of the frame; with the
  // upscaler, by its own timers)
  if (KODI::UTILS::STEREO3D::TimerBegins(m_stereoRole))
  {
    if (apart)
      Hdr10AdaptTimerMark(true, false, upscaling, sharpened && BridgeExtrasNew(serial));
    else
      ConvTimerMark(true);
  }
  const bool reconstructed = m_dvConvertBridge->PrepareConversion(
      layer, enhancement, metadata, view, m_nWidth, m_nHeight, serial, layerNotDecoded, epoch);
  LutDrawn(reconstructed, m_dvConvertBridge->LutApplied(), m_dvConvertBridge->LutFailed());
  // Hades: the upscaler's shaders did not draw this picture as they should (the bridge drew it without
  // them, and draws the rest without them)
  if (upscaling && m_dvConvertBridge->UpscalerUncomposed())
    DisableUpscaler("the composer of ETSI GS CCM 001 did not compose a picture of this Dolby Vision "
                    "video, so its shaders would have read the luma of the base layer");
  else if (upscaling && m_dvConvertBridge->UpscalerFailed())
    DisableUpscaler("libplacebo could not draw its shaders on this GPU");
  // ... or the picture before it, when this one could not be reconstructed and that one is
  // still whole: in the same run of the stream, or where the caller cannot show this one's base
  // layer instead (Hades: DVBRIDGE::ConversionRepeats())
  // Hades: into the place of this frame, all of it, and nowhere else: Kodi draws black around it
  // (CLinuxRendererGLES::DrawBlackBars(), around a destination in whole pixels in full screen,
  // CBaseRenderer::CalcDestRect()). A picture shown again for one that could not be reconstructed
  // may be of another place (the view changed in between): it is cut to this one, and what of this
  // one it does not cover is made black. It was copied at its own place: over the bars where that
  // place was the larger, and with what the buffer held before around it where it was the smaller.
  // (Hades: in the eye that Kodi draws now, the picture moved there: PlainPictureEye())
  const dvbridge_gl_rect area{place.dstX + shiftX, place.dstY + shiftY, place.dstWidth,
                              place.dstHeight};
  // (Hades: never for a view of a 3D picture: the picture before may be of the other eye)
  if ((!reconstructed &&
       (m_stereoRole != KODI::UTILS::STEREO3D::Role::NONE ||
        !DVBRIDGE::ConversionRepeats(m_dvConvertBridge->ConvertedEpoch() == epoch, showsBase))) ||
      !m_dvConvertBridge->CopyConversion(KODI::RENDERING::OutputFramebuffer(), m_nWidth,
                                         m_nHeight, UseLimitedColor(), &area, shiftX, shiftY))
  {
    if (KODI::UTILS::STEREO3D::TimerEnds(m_stereoRole))
    {
      if (apart)
      {
        Hdr10AdaptTimerMark(false);
        if (upscaling)
        {
          ++m_upscaleStats.notMapped;
          UpscaleStatsLog(false);
        }
      }
      else
        ConvTimerMark(false);
    }
    // (Hades: nothing reconstructed in this frame, for the player information)
    m_dvConvertBridge->ConversionNotShown();
    // A failed repeat keeps the texture available for another attempt.
    // Stop reporting the last successful copy until one is shown again.
    m_dvConvertShown = {};
    if (reconstructed)
      m_dvConvertWhy = "its copy into the window failed";
    else
      m_dvConvertWhy = "the bridge did not rebuild it: " + m_dvConvertBridge->LastFailure();
    return -1;
  }
  // Hades: a new picture, as it turned out to be drawn (with the residual of its layer or not), timed and committed
  // with this pass; one drawn again (the same serial) is not measured. Drawn again: shown from what was drawn before,
  // the same picture at the same place or a view of a 3D picture that the bridge's renderer held, which costs the GPU
  // next to nothing and was timed as a picture that keeps up (CDVBridgeGLES::ConversionDrawnNow()); a 3D picture of
  // which any view was drawn now is a new one.
  if (KODI::UTILS::STEREO3D::TimerBegins(m_stereoRole))
    m_convDrawnNow = false;
  m_convDrawnNow = m_convDrawnNow || (reconstructed && m_dvConvertBridge->ConversionDrawnNow());
  {
    CDVConvertStep::Frame frame;
    if (reconstructed && m_convDrawnNow)
    {
      const bool residual = m_dvConvertBridge->ResidualDrawn();
      frame.valid = true;
      frame.format = CDVFrameLoad::Residual(format, residual);
      frame.level = m_dvConvertBridge->StepLevel();
      frame.ladder = m_dvConvertBridge->StepLevels(residual);
    }
    if (KODI::UTILS::STEREO3D::TimerEnds(m_stereoRole))
    {
      if (apart)
      {
        Hdr10AdaptTimerMark(false);
        if (upscaling)
        {
          ++(reconstructed ? m_upscaleStats.mapped : m_upscaleStats.kept);
          UpscaleStatsLog(false);
        }
      }
      else
        ConvTimerMark(false, frame);
    }
    // (Hades: one drawn with the upscaler, or sharpened, is none of the step-down's, above)
    m_convStepDrawn = apart ? CDVConvertStep::Frame() : frame;
  }
  // Hades: the video analyser, while it is open: this picture as composed, and as the settings saved map it
  // where the picture profile changed them (ScopesAside()), after the time of its own passes
  if (HADES_SCOPES::IsActive() && reconstructed && layer.stereo == 0 &&
      m_stereoRole == KODI::UTILS::STEREO3D::Role::NONE)
    ScopesAside(*m_dvConvertBridge, layer, enhancement, &metadata, nullptr, view, m_dvConvertMapping,
                m_dvConvertWithout, false, false);
  m_dvConvertShown = std::chrono::steady_clock::now();
  m_conversionCopied = true;
  // Hades: the light of this picture, for the player information (once for a picture shown again)
  if (reconstructed && (serial == 0 || serial != m_convertLightSerial))
  {
    m_convertLightSerial = serial;
    dvbridge_level1 light{};
    if (dvbridge_level1_effective(metadata.Data(), metadata.Size(), &light))
    {
      m_convertLight = {static_cast<int>(light.l1[0]), static_cast<int>(light.l1[1]),
                        static_cast<int>(light.l1[2])};
      m_lightSeen.Picture(m_convertLight[1], m_convertLight[2]);
    }
    else
      m_convertLight = {-1, -1, -1};
  }
  // Hades: a picture that the bridge drew, not one shown again (the same serial: the pause, each
  // refresh), for the power profile of the GPU (GPUPOWER)
  if (reconstructed && m_gpuPower && (serial == 0 || serial != m_gpuPowerSerial))
  {
    m_gpuPowerSerial = serial;
    m_gpuPower->Drawn(GPUPOWER::Drawing::CONVERSION);
  }
  // A reconstruction that was not copied cannot advance the HDR10+ scene. If this
  // frame is a copy of the last good picture, use its packet again, with the current overlay.
  if (m_dvConvertMapping.target != DVBRIDGE_HDR10_TARGET_SDR &&
      m_stereoRole == KODI::UTILS::STEREO3D::Role::NONE)
  {
    if (reconstructed)
      m_dvPlusCopied = DVConversionHDR10Plus(timed ? layer.pts : DVD_NOPTS_VALUE, metadata);
    else if (m_dvPlusRestart.load())
      m_dvPlusCopied.reset();
    SetHDR10Plus(m_dvPlusCopied);
    // The first picture of a scene or mode can still replace that packet before the flip.
    if (reconstructed && timed)
      DVPlusMeasure(layer, metadata);
  }
  // Hades: the depth of the output it goes out through, asked once it has gone out (of HDR10: the
  // question is that of its HDR signalling, which an SDR output has none of)
  if (DVDepth expected = DVDepth::UNKNOWN;
      m_dvConvertMapping.target != DVBRIDGE_HDR10_TARGET_SDR &&
      m_outDepth.compare_exchange_strong(expected, DVDepth::PENDING))
    m_outDepthWaits = 0;
  if (!reconstructed)
    m_dvConvertWhy = "the bridge did not rebuild it, the last picture rebuilt shown instead: " +
                     m_dvConvertBridge->LastFailure();
  return reconstructed ? 1 : 0;
}

CDVBridgeGLES* CWinSystemGbmGLESContext::ConversionBridge(bool dolbyVision)
{
  if (!m_dvConvertBridge)
  {
    m_dvConvertBridge = std::make_unique<CDVBridgeGLES>();
    if (dolbyVision)
    {
      // Hades: composed as the settings say when the bridge is made (videoscreen.hadesdvcomposer)
      m_dvConvertBridge->UseComposer(ConversionComposerCCM());
      // (and its gamut mapping table: videoscreen.hadesdvgamutfine)
      m_dvConvertBridge->UseGamutTable(ConversionFineGamut());
    }
  }
  return m_dvConvertBridge->InitializeConversion() ? m_dvConvertBridge.get() : nullptr;
}

void CWinSystemGbmGLESContext::DVConversionAhead(bool dolbyVision)
{
  // (a mapping that is off draws with no gamut mapping table, and one that is not valid is set by
  // the first picture as it is now: SetConversionMapping() fails the same way then)
  if (!m_dvConvertMapping.enabled || !dvbridge_hdr10_mapping_valid(&m_dvConvertMapping))
    return;
  if (CDVBridgeGLES* bridge = ConversionBridge(dolbyVision))
    bridge->SetConversionMapping(m_dvConvertMapping);
}

namespace
{
// Hades: what a picture mapped as mapping says is in, as the bridge draws it aside (full range): an SDR
// output's signal in its container, or PQ in BT.2020 (dvbridge_render_hdr10())
HADES_SCOPES::Signal AsideSignalOf(const dvbridge_hdr10_mapping& mapping)
{
  HADES_SCOPES::Signal signal;
  if (mapping.target == DVBRIDGE_HDR10_TARGET_SDR)
  {
    signal.transfer = HADES_SCOPES::Transfer::SDR;
    if (mapping.enabled)
      signal.SetSdrTarget(mapping.peak, mapping.gamma != 0.0f ? mapping.gamma
                                                             : mapping.gamma22 ? 2.2f : 2.4f);
    signal.primaries = mapping.gamut == DVBRIDGE_HDR10_GAMUT_BT2020   ? HADES_SCOPES::Primaries::BT2020
                       : mapping.gamut == DVBRIDGE_HDR10_GAMUT_P3_D65 ? HADES_SCOPES::Primaries::P3D65
                                                                      : HADES_SCOPES::Primaries::BT709;
  }
  else
  {
    signal.transfer = HADES_SCOPES::Transfer::PQ;
    signal.primaries = HADES_SCOPES::Primaries::BT2020;
  }
  return signal;
}
} // namespace

bool CWinSystemGbmGLESContext::ScopesAside(CDVBridgeGLES& bridge,
                                           const CDVBridgeGLES::Layer& layer,
                                           const AVFrame* enhancement,
                                           const CDVMetadataBuffer* metadata,
                                           const dvbridge_plain* plain,
                                           const dvbridge_view& view,
                                           const dvbridge_hdr10_mapping& mapping,
                                           const WithoutProfile& without,
                                           bool lowLatency,
                                           bool afterInput)
{
  HADES_SCOPES::AsideAsk ask;
  ask.composed = metadata != nullptr;
  ask.lowLatency = lowLatency;
  ask.afterInput = afterInput;
  // the measurement of the scenes of a plain picture (SceneLeaveOut()), where the profile changes it: a
  // picture drawn aside is drawn with the scene as it was measured
  const std::optional<int> specks =
      plain && plain->scene.present
          ? KODI::SETTINGS::PROFILES::Override(CSettings::SETTING_VIDEOSCREEN_HADESHDR10SPECKS,
                                               DVBRIDGE::VideoNumber())
          : std::nullopt;
  const bool sceneProfiled =
      specks && (*specks != 0) != m_sceneSpecks.load(std::memory_order_relaxed);
  if (without.profiled && without.mapping.enabled)
  {
    if (dvbridge_hdr10_mapping_same(&without.mapping, &mapping))
      ask.compare = sceneProfiled ? HADES_SCOPES::Compare::SCENE : HADES_SCOPES::Compare::SAME;
    else
    {
      ask.compare = HADES_SCOPES::Compare::MEASURED;
      ask.compareSignal = AsideSignalOf(without.mapping);
      ask.compareSceneKept = sceneProfiled;
    }
  }
  else if (sceneProfiled)
    ask.compare = HADES_SCOPES::Compare::SCENE;
  // the picture as composed at its own size (the part of it shown); the one compared at the size it is
  // shown at
  dvbridge_view composedView = view;
  composedView.dst_x = composedView.dst_y = 0;
  composedView.dst_width = std::max(1, static_cast<int>(std::lround(view.src_x1 - view.src_x0)));
  composedView.dst_height = std::max(1, static_cast<int>(std::lround(view.src_y1 - view.src_y0)));
  dvbridge_view shownView = view;
  shownView.dst_x = shownView.dst_y = 0;
  return HADES_SCOPES::TapAside(
      ask,
      [&](bool composed, HADES_SCOPES::AsidePicture& picture)
      {
        return composed ? bridge.DrawAside(layer, enhancement, metadata, plain, composedView,
                                           composedView.dst_width, composedView.dst_height, nullptr,
                                           picture)
                        : bridge.DrawAside(layer, enhancement, metadata, plain, shownView,
                                           shownView.dst_width, shownView.dst_height,
                                           &without.mapping, picture);
      },
      [this] { ScopesAsideRelease(); });
}

void CWinSystemGbmGLESContext::ScopesAsideRelease()
{
  if (m_dvConvertBridge)
    m_dvConvertBridge->DropAside();
  if (m_dvBridge)
    m_dvBridge->DropAside();
}

int CWinSystemGbmGLESContext::RenderPlainMapping(const CDVBridgeGLES::Layer& layer,
                                                 const dvbridge_plain& plain,
                                                 const CRect& source,
                                                 const CRect& dest,
                                                 unsigned int serial)
{
  // Hades: a picture of a 3D video, a view at a time, as a reconstructed one (RenderDVConversion())
  if (layer.stereo != 0 && m_stereoRole == KODI::UTILS::STEREO3D::Role::NONE)
    return RenderStereoParts(
        layer, source, dest, serial,
        [&](const CDVBridgeGLES::Layer& view, const CRect& from, const CRect& to)
        { return RenderPlainMapping(view, plain, from, to, serial); });
  if (layer.stereo == 0 && m_stereoRole == KODI::UTILS::STEREO3D::Role::NONE)
    StereoPartsLetGo();
  // As a reconstructed picture is drawn (RenderDVConversion()): the part of the source that Kodi
  // shows, at the place Kodi gives it, into the window alone (Hades: in the eye that Kodi draws
  // now where the window is split between the eyes, PlainPictureEye())
  CRect from = source;
  CRect to = dest;
  int shiftX = 0;
  int shiftY = 0;
  if (m_stereoRole == KODI::UTILS::STEREO3D::Role::NONE &&
      !PlainPictureEye(from, to, shiftX, shiftY))
    return DVBRIDGE::CONVERSION_NOT_ASKED;
  const DVBRIDGE::ConversionPlace place =
      DVBRIDGE::PlaceConversion(from.x1, from.y1, from.x2, from.y2, to.x1, to.y1, to.x2, to.y2,
                                layer.width, layer.height, m_nWidth, m_nHeight);
  if (!place.valid)
    return DVBRIDGE::CONVERSION_NOT_ASKED;
  dvbridge_view view{};
  view.src_x0 = place.srcX0;
  view.src_y0 = place.srcY0;
  view.src_x1 = place.srcX1;
  view.src_y1 = place.srcY1;
  view.dst_x = place.dstX;
  view.dst_y = place.dstY;
  view.dst_width = place.dstWidth;
  view.dst_height = place.dstHeight;
  GLint target = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &target);
  // (the window: OutputFramebuffer(), as RenderDVConversion())
  if (target != static_cast<GLint>(KODI::RENDERING::OutputFramebuffer()))
    return DVBRIDGE::CONVERSION_NOT_ASKED;
  // Hades: the planes of this picture (mapped), measured by the video analyser while it is
  // open (its input: HadesScopesInput.h), before its passes are timed; nothing of them changes
  if (HADES_SCOPES::IsActive() && layer.stereo == 0 &&
      m_stereoRole == KODI::UTILS::STEREO3D::Role::NONE)
    HADES_SCOPES::TapInput(layer, plain, place.srcX0, place.srcY0, place.srcX1, place.srcY1);
  if (!ConversionBridge(false))
    return -1;
  // (Hades: with the picture profile chosen since the video started, as RenderDVConversion())
  if (KODI::UTILS::STEREO3D::TimerBegins(m_stereoRole))
    ProfileMappingsReread();
  m_dvConvertBridge->SetConversionMapping(WithFilmBlack(m_dvConvertMapping, layer.video));
  // Hades: sharpened as it is copied, where that is asked for (PictureSharpness()); and the colour set by hand (3.0)
  const bool extras = BridgeExtras(false, false, ConversionPrimaries(), true);
  // Hades: adapted to the display (an HDR10 target): what it costs, in the line of every 10 s
  const bool adapted = m_dvConvertMapping.enabled &&
                       m_dvConvertMapping.target == DVBRIDGE_HDR10_TARGET_HDR10;
  if (adapted)
  {
    if (const uint32_t video = m_hdr10Adapt.Video(); video != m_hdr10AdaptStatsVideo)
    {
      m_hdr10AdaptStatsVideo = video;
      m_hdr10AdaptStats = {};
      m_hdr10AdaptStats.start = std::chrono::steady_clock::now();
      for (auto& timer : m_hdr10AdaptTimers)
        timer.adapted = false;
    }
  }
  BridgeUpscaler();
  const bool upscaling = m_upscaleMethod.load(std::memory_order_relaxed) != 0;
  // (Hades: at once into the window where it can be, as RenderDVConversion())
  m_dvConvertBridge->SetConversionTarget(KODI::RENDERING::OutputFramebuffer(), UseLimitedColor(), GetOutputCodeBits(),
                                         ConversionOfWindow(layer, view, shiftX, shiftY));
  // HDR10 adaptation and the upscaler draw the same picture. Share one timer
  // so a slow upscaler can be turned off without turning off the mapping.
  // (Hades: and the sharpening, which goes before the upscaler: m_bridgeExtras)
  if (adapted || upscaling || extras)
  {
    Hdr10AdaptTimerCollect();
    Hdr10AdaptTimerMark(true, adapted, upscaling, extras && BridgeExtrasNew(serial));
  }
  else
    ConversionTimesDisjoint();
  // Hades: the 3D LUT of the display for what the picture goes out as (DisplayLut.h)
  m_dvConvertBridge->SetLuts(LutFor(ConversionLutOutput(), ConversionSdrGamut(), layer.video), LutHalf());
  const bool mapped =
      m_dvConvertBridge->PreparePlain(layer, plain, view, m_nWidth, m_nHeight, serial);
  LutDrawn(mapped, m_dvConvertBridge->LutApplied(), m_dvConvertBridge->LutFailed());
  // ... or the picture before it, mapped whole, where this one could not be (none: Kodi draws it)
  // (Hades: never the one before for a view of a 3D picture: it may be of the other eye)
  const dvbridge_gl_rect area{place.dstX + shiftX, place.dstY + shiftY, place.dstWidth,
                              place.dstHeight};
  const bool copied =
      (mapped || m_stereoRole == KODI::UTILS::STEREO3D::Role::NONE) &&
      m_dvConvertBridge->CopyConversion(KODI::RENDERING::OutputFramebuffer(), m_nWidth,
                                        m_nHeight, UseLimitedColor(), &area, shiftX, shiftY);
  if (adapted || upscaling || extras)
    Hdr10AdaptTimerMark(false);
  // Timestamp the completed picture once for the pass, HDR10 and scaler reports.
  const auto now = std::chrono::steady_clock::now();
  if (adapted)
  {
    ++(!copied ? m_hdr10AdaptStats.notMapped : mapped ? m_hdr10AdaptStats.mapped
                                                      : m_hdr10AdaptStats.kept);
    if (copied)
      m_hdr10AdaptShownNs.store(
          std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count(),
          std::memory_order_relaxed);
    Hdr10AdaptStatsLog(false, now);
  }
  if (upscaling)
  {
    ++(!copied ? m_upscaleStats.notMapped : mapped ? m_upscaleStats.mapped : m_upscaleStats.kept);
    UpscaleStatsLog(false, now);
  }
  ConversionPassTimes(false, now);
  // Hades: the upscaler's shaders failed on this GPU (the bridge drew the picture without them)
  if (m_upscaleMethod.load(std::memory_order_relaxed) != 0 && m_dvConvertBridge->UpscalerFailed())
    DisableUpscaler("libplacebo could not draw its shaders on this GPU");
  // Hades: the video analyser, while it is open: this picture as the settings saved map it, where the
  // picture profile changed them (ScopesAside()), after the time of its own passes (its input was measured
  // above)
  if (HADES_SCOPES::IsActive() && mapped && layer.stereo == 0 &&
      m_stereoRole == KODI::UTILS::STEREO3D::Role::NONE)
    ScopesAside(*m_dvConvertBridge, layer, nullptr, nullptr, &plain, view, m_dvConvertMapping,
                m_dvConvertWithout, false, true);
  if (!copied)
    return -1;
  m_conversionCopied = true;
  // Hades: as for a reconstructed picture (RenderDVConversion())
  if (mapped && m_gpuPower && (serial == 0 || serial != m_gpuPowerSerial))
  {
    m_gpuPowerSerial = serial;
    m_gpuPower->Drawn(GPUPOWER::Drawing::MAPPING);
  }
  return mapped ? 1 : 0;
}

// Hades: the upscalers (videoplayer.hadesupscaler*, UpscalerChoice.h, dvbridge_upscale.h)
static_assert(KODI::UPSCALER::OFF == DVBRIDGE_UPSCALE_OFF &&
                  KODI::UPSCALER::RAVU == DVBRIDGE_UPSCALE_RAVU &&
                  KODI::UPSCALER::FSRCNNX8 == DVBRIDGE_UPSCALE_FSRCNNX8 &&
                  KODI::UPSCALER::FSRCNNX16 == DVBRIDGE_UPSCALE_FSRCNNX16 &&
                  KODI::UPSCALER::AIUPSCALE == DVBRIDGE_UPSCALE_AIUPSCALE &&
                  KODI::UPSCALER::AIUPSCALE_LINEART == DVBRIDGE_UPSCALE_AIUPSCALE_LINEART &&
                  KODI::UPSCALER::ARTCNN == DVBRIDGE_UPSCALE_ARTCNN &&
                  KODI::UPSCALER::ACNET == DVBRIDGE_UPSCALE_ACNET,
              "the settings, UpscalerChoice.h and dvbridge_upscale.h number the upscalers alike");

std::optional<std::pair<float, float>> CWinSystemGbmGLESContext::DrawnSdrTarget() const
{
  if (!m_conversionCopied || !m_dvConvertBridge || (m_dvSignalling && !m_dvMenus) ||
      m_outputHandover.HeldHdr10Tunnel())
    return std::nullopt;
  const auto* picture = m_dvConvertBridge->DrawnPictureInfo();
  if (!picture || !picture->mapped || !(picture->sdr_white > 0.0f && picture->sdr_gamma > 0.0f))
    return std::nullopt;
  return std::pair{picture->sdr_white, picture->sdr_gamma};
}

// Read the last successful picture when details are requested. This never queries the GPU.
void CWinSystemGbmGLESContext::VideoProcessing(
    std::map<std::string, std::string>& info,
    KODI::UTILS::PLAYERINFO::PictureProcessing& processing) const
{
  const auto scaleWord = [&processing](int id, const char* text)
  {
    processing.scaling = id;
    return EstuaryWord(id, text);
  };
  const auto toneWord = [&processing](int id, const char* text)
  {
    processing.mapping = id;
    return EstuaryWord(id, text);
  };
  const bool tunnel = m_outputHandover.HeldHdr10Tunnel();
  const bool native = m_dvSignalling && !tunnel && !m_dvMenus;
  const auto* picture = !native && !tunnel && m_conversionCopied && m_dvConvertBridge
                            ? m_dvConvertBridge->DrawnPictureInfo()
                            : nullptr;
  const auto scaling = [&]() -> std::string {
    if (!m_upscaleRequested)
      return scaleWord(64566, "Hades upscaler off");
    if (!UpscalerUsable())
      return scaleWord(64567, "Upscaler stopped (slow or failed)");
    int method = 0;
    bool small = m_upscaleSmall;
    if (native && m_dvShown.valid)
    {
      method = m_dvShown.upscaler;
      small = m_dvShown.tooSmall;
    }
    else if (picture && picture->upscaler != 0)
    {
      const auto& v = picture->view;
      small = !KODI::UPSCALER::ShadersRun(picture->upscaler, v.src_x1 - v.src_x0,
                                            v.src_y1 - v.src_y0, v.dst_width, v.dst_height);
      if (!small)
        method = picture->upscaler;
    }
    if (method != 0)
    {
      const char* name = dvbridge_upscale_name(method);
      if (name)
      {
        processing.method = method;
        return scaleWord(64568, "Scaling") + "  " + name;
      }
    }
    if (small)
      return scaleWord(64569, "Upscaler skipped (too little zoom)");
    if (tunnel)
      return scaleWord(64570, "No upscaler over the HDR tunnel");
    return scaleWord(64571, "Upscaler unused for this picture");
  };

  const auto tone = [&]() -> std::string {
    int curve = -1;
    bool profiled = false;
    bool fromPlayer = false;
    bool dynamic = false;
    bool fits = false;
    if (native && m_dvBridge && m_dvShown.valid)
    {
      const auto& detail = m_dvBridge->GetPresentedDetail();
      if (!detail.valid)
        return toneWord(64572, "Waiting for picture data");
      if (static_cast<unsigned int>(detail.transport) <= 3)
        processing.transport = detail.transport == 3 ? 2 : 1;
      if (detail.transport != 3)
        return toneWord(64573, "Tones mapped by TV (TV-led DV)");
      if (!m_dvLowLatencyMappingSet || !m_dvLowLatencyMapping.enabled)
        return toneWord(64574, "No Hades tone curve");
      dynamic = detail.hdr10PlusCurve;
      fits = detail.hdr10PlusFits;
      curve = m_dvLowLatencyMapping.curve;
      profiled = m_dvLowLatencyWithout.profiled && m_dvLowLatencyWithout.mapping.curve != curve;
    }
    else if (picture && picture->mapped)
    {
      dynamic = picture->hdr10plus;
      fits = picture->fits;
      curve = picture->curve;
      fromPlayer = m_curveFromPlayer && curve == DVBRIDGE_HDR10_CURVE_BT2390_LIBPLACEBO;
      profiled = m_dvConvertWithout.profiled && m_dvConvertWithout.mapping.curve != curve;
    }
    else if (tunnel || (picture && picture->hdr))
      return toneWord(64575, "HDR mapped by the display");
    else
      return toneWord(64574, "No Hades tone curve");

    if (dynamic)
      return fits ? toneWord(64576, "HDR10+ within display range")
                  : toneWord(64577, "Tone curve from HDR10+ metadata");
    const char* name = nullptr;
    switch (curve)
    {
      case DVBRIDGE_HDR10_CURVE_SPLINE: name = "libplacebo spline"; break;
      case DVBRIDGE_HDR10_CURVE_BT2390: name = "BT.2390"; break;
      case DVBRIDGE_HDR10_CURVE_BT2390_LIBPLACEBO: name = "BT.2390 (libplacebo)"; break;
      case DVBRIDGE_HDR10_CURVE_ST2094_10: name = "SMPTE ST 2094-10"; break;
      case DVBRIDGE_HDR10_CURVE_SPLINE_SHADOWS: name = "Spline, shadows kept"; break;
      default: return toneWord(64572, "Waiting for picture data");
    }
    processing.curve = curve + 1;
    const auto label = fromPlayer ? toneWord(64578, "Curve (video)")
                       : profiled ? toneWord(64579, "Curve (profile)")
                                  : toneWord(64580, "Tone curve");
    return label + "  " + name;
  };
  info["hades.video.scaling"] = scaling();
  info["hades.video.tonemap"] = tone();
  // The settings can already be for a later video. A cached or repeated picture keeps
  // its own target, even when HDR10+ supplies the tone curve.
  if (picture && picture->mapped && picture->sdr_white > 0.0f && picture->sdr_gamma > 0.0f)
  {
    info["hades.video.sdrwhite"] = StringUtils::Format("{:.0f}", picture->sdr_white);
    info["hades.video.sdrgamma"] = StringUtils::Format("{:.1f}", picture->sdr_gamma);
  }
}

void CWinSystemGbmGLESContext::TakeUpscaler(int method,
                                            int asked,
                                            KODI::UPSCALER::From from,
                                            const VideoPicture& picture,
                                            bool upscaled,
                                            bool mapped,
                                            const char* why,
                                            bool dolbyVision,
                                            bool native)
{
  const int selected = UpscalerUsable() ? method : 0;
  if (selected != m_upscaleMethod.load(std::memory_order_relaxed) ||
      native != m_upscaleNative.load(std::memory_order_relaxed))
  {
    // Only pictures drawn with the current method can stop it. Keep the
    // other measurements of a pending picture for their original reports.
    m_upscaleStats = {};
    m_upscaleConfirmOverload = false;
    m_upscaleStats.start = std::chrono::steady_clock::now();
    m_upscalePace = {};
    m_upscaleHold.Reset();
    for (auto& timer : m_hdr10AdaptTimers)
      timer.upscaled = false;
    for (auto& timer : m_dvGpuTimers)
      timer.upscaled = false;
  }
  m_upscaleMethod = selected;
  m_upscaleNative = native;
  m_conversionCopied = false;
  m_upscaleRequested = asked != 0;
  m_upscaleSmall = why && std::string_view(why) == KODI::UPSCALER::NOT_LARGE_ENOUGH;
  if (asked == 0)
    return; // (no setting asks for one: nothing to say)
  const char* name = dvbridge_upscale_name(asked);
  const bool hdr = picture.color_transfer == AVCOL_TRC_SMPTE2084 ||
                   picture.color_transfer == AVCOL_TRC_ARIB_STD_B67;
  std::string line;
  if (!UpscalerUsable())
    line =
        StringUtils::Format("Upscaler: {} ({}) is not used for the rest of this video: it failed "
                            "or was too slow earlier in it",
                            name ? name : "unknown", KODI::UPSCALER::FromName(from));
  else if (!name)
    line = StringUtils::Format("Upscaler: the settings ask for upscaler {}, which this build does "
                               "not have ({}): Kodi's scaling",
                               asked, KODI::UPSCALER::FromName(from));
  else if (upscaled)
    line = StringUtils::Format(
        "Upscaler: {} draws this {}x{} {} video ({}), by the bridge: its luma doubled by the "
        "upscaler's shaders, the rest of the scaling and its chroma with Lanczos 3, nothing mapped",
        name, picture.iWidth, picture.iHeight, hdr ? "HDR" : "SDR", KODI::UPSCALER::FromName(from));
  else if (native && dolbyVision && method != 0)
    line = StringUtils::Format(
        "Upscaler: {} draws this {}x{} Dolby Vision video ({}) as it goes out natively, where it is drawn "
        "larger than it is (its shaders run only then): its luma composed by the composer of ETSI GS CCM 001 "
        "and drawn larger by the upscaler's shaders, then brought to its place with Lanczos 3 in the "
        "composer's representation, its chroma with Lanczos 3 as before",
        name, picture.iWidth, picture.iHeight, KODI::UPSCALER::FromName(from));
  else if (mapped && dolbyVision)
    line = StringUtils::Format(
        "Upscaler: {} draws this {}x{} Dolby Vision video ({}) as the bridge rebuilds it as HDR10 or "
        "SDR, its luma composed first by the composer of ETSI GS CCM 001, where it is drawn larger "
        "than it is (its shaders run only then)",
        name, picture.iWidth, picture.iHeight, KODI::UPSCALER::FromName(from));
  else if (mapped)
    line =
        StringUtils::Format("Upscaler: {} draws this {}x{} HDR video ({}) with the mapping that "
                            "the bridge makes of it, "
                            "where it is drawn larger than it is (its shaders run only then)",
                            name, picture.iWidth, picture.iHeight, KODI::UPSCALER::FromName(from));
  else
    line =
        StringUtils::Format("Upscaler: {} is chosen for this {}x{} video ({}) and not used: {}; "
                            "{}",
                            name, picture.iWidth, picture.iHeight, KODI::UPSCALER::FromName(from),
                            why ? why : "the picture is not one it is drawn for",
                            native ? "the bridge's own scaling" : "Kodi's scaling");
  if (line != m_upscaleTold)
  {
    CLog::Log(LOGINFO, "{}", line);
    m_upscaleTold = line;
  }
}

bool CWinSystemGbmGLESContext::ConversionComposesCCM() const
{
  return ConversionComposerCCM();
}

void CWinSystemGbmGLESContext::DisableUpscaler(const char* reason, bool tellOnScreen)
{
  const int method = m_upscaleMethod.exchange(0);
  if (m_upscaleDisabled.exchange(true))
    return;
  const char* name = dvbridge_upscale_name(method);
  CLog::Log(LOGWARNING,
            "Upscaler: {} is turned off for the rest of this video: {}. The video goes on with "
            "Kodi's scaling (or, where the bridge maps or rebuilds it, without the upscaler)",
            name && method ? name : "the upscaler", reason ? reason : "it failed");
  if (tellOnScreen)
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning,
                                          CGUIUtils::GetHadesString(62072, 54072),
                                          CGUIUtils::GetHadesString(62073, 54073), 8000, false);
}

bool CWinSystemGbmGLESContext::BridgeUpscaler()
{
  // the upscaler of this video on the bridge, or none (OFF: every picture as before); one that cannot
  // be loaded is turned off for the video, and the bridge is left with none
  const int method = UpscalerUsable() ? m_upscaleMethod.load(std::memory_order_relaxed) : 0;
  std::string why;
  if (m_dvConvertBridge->SetUpscaler(method, why))
    return true;
  DisableUpscaler(StringUtils::Format("its shaders could not be loaded ({})", why).c_str());
  m_dvConvertBridge->SetUpscaler(0, why);
  return false;
}

int CWinSystemGbmGLESContext::NativeUpscaler()
{
  // (as BridgeUpscaler(), on the bridge of native output; none for a video that is not native, whose
  // upscaler is the conversion bridge's)
  if (!m_dvBridge)
    return 0;
  const int method =
      UpscalerUsable() && m_upscaleNative.load(std::memory_order_relaxed)
          ? m_upscaleMethod.load(std::memory_order_relaxed)
          : 0;
  std::string why;
  if (m_dvBridge->SetUpscaler(method, why))
    return method;
  DisableUpscaler(StringUtils::Format("its shaders could not be loaded ({})", why).c_str());
  m_dvBridge->SetUpscaler(0, why);
  return 0;
}

int CWinSystemGbmGLESContext::RenderUpscaled(const CDVBridgeGLES::Layer& layer,
                                             const dvbridge_plain& plain,
                                             const CRect& source,
                                             const CRect& dest,
                                             unsigned int serial,
                                             const std::function<void(CDVBridgeGLES::Layer&)>& bands)
{
  // As a picture mapped to SDR is drawn (RenderPlainMapping()): the part of the source that Kodi
  // shows, at the place Kodi gives it, into the window alone; drawn as it is (no mapping), with the
  // upscaler of the video
  if (!UpscalerUsable() || m_upscaleMethod.load(std::memory_order_relaxed) == 0)
    return -1;
  // (Hades: in the eye that Kodi draws now where the window is split between the eyes:
  // PlainPictureEye())
  CRect from = source;
  CRect to = dest;
  int shiftX = 0;
  int shiftY = 0;
  if (!PlainPictureEye(from, to, shiftX, shiftY))
    return DVBRIDGE::CONVERSION_NOT_ASKED;
  const DVBRIDGE::ConversionPlace place =
      DVBRIDGE::PlaceConversion(from.x1, from.y1, from.x2, from.y2, to.x1, to.y1, to.x2, to.y2,
                                layer.width, layer.height, m_nWidth, m_nHeight);
  if (!place.valid)
    return DVBRIDGE::CONVERSION_NOT_ASKED;
  dvbridge_view view{};
  view.src_x0 = place.srcX0;
  view.src_y0 = place.srcY0;
  view.src_x1 = place.srcX1;
  view.src_y1 = place.srcY1;
  view.dst_x = place.dstX;
  view.dst_y = place.dstY;
  view.dst_width = place.dstWidth;
  view.dst_height = place.dstHeight;
  GLint target = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &target);
  // (the window: OutputFramebuffer(), as RenderDVConversion())
  // (Hades: or, for an SDR video that goes out in HDR10, the framebuffer that is converted into it: in full range at
  // 10 bits, and with no 3D LUT, which is of the SDR of the display)
  const bool sdrAsHdr10 = m_sdrAsHdr10 && m_dvMenusSdrBound;
  if (target != static_cast<GLint>(KODI::RENDERING::OutputFramebuffer()) && !sdrAsHdr10)
    return DVBRIDGE::CONVERSION_NOT_ASKED;
  const auto into = static_cast<GLuint>(target);
  const bool limited = !sdrAsHdr10 && UseLimitedColor();
  // Hades: the planes of this picture (upscaled), measured by the video analyser while it is
  // open (its input: HadesScopesInput.h), before its passes are timed; nothing of them changes
  if (HADES_SCOPES::IsActive() && layer.stereo == 0 &&
      m_stereoRole == KODI::UTILS::STEREO3D::Role::NONE)
    HADES_SCOPES::TapInput(layer, plain, place.srcX0, place.srcY0, place.srcX1, place.srcY1);
  if (!ConversionBridge(false))
    return -1;
  m_dvConvertBridge->SetConversionMapping(dvbridge_hdr10_mapping{});
  // Hades: what it has besides: the bands of an 8-bit one smoothed in its planes, and sharpened as it is copied
  const bool extras = BridgeExtras(static_cast<bool>(bands), false,
                                   plain.sdr == DVBRIDGE_PLAIN_HDR ||
                                           plain.sdr_container == DVBRIDGE_PLAIN_PRIM_BT2020
                                       ? KODI::PICTURE_EXTRAS::Primaries::BT2020
                                       : KODI::PICTURE_EXTRAS::Primaries::BT709,
                                   true);
  m_dvConvertBridge->SetConversionTarget(into, limited, sdrAsHdr10 ? 10 : GetOutputCodeBits());
  if (!BridgeUpscaler())
    return -1;
  Hdr10AdaptTimerCollect();
  Hdr10AdaptTimerMark(true, false, true, extras && BridgeExtrasNew(serial));
  CDVBridgeGLES::Layer smoothed = layer;
  if (bands && !m_bridgeExtras.Out(KODI::PICTURE_EXTRAS::Extra::BANDS))
    bands(smoothed);
  // Hades: the 3D LUT of the display (DisplayLut.h): an SDR picture drawn as it is takes the LUT for SDR, of the
  // container it goes out in (BT.709, or BT.2020: dvbridge_plain::sdr_container); an HDR one goes out for the display
  // to map, and takes none; nor does an SDR one that goes out inside HDR10, which takes the film's own colour alone
  m_dvConvertBridge->SetLuts(
      LutFor(sdrAsHdr10                        ? DISPLAY_LUT::Output::SDR_IN_HDR
             : plain.sdr != DVBRIDGE_PLAIN_HDR ? DISPLAY_LUT::Output::SDR_AS_IS
                                               : DISPLAY_LUT::Output::HDR_DISPLAY_MAPS,
             plain.sdr_container == DVBRIDGE_PLAIN_PRIM_BT2020 ? DISPLAY_LUT::GAMUT_BT2020
                                                               : DISPLAY_LUT::GAMUT_BT709,
             layer.video),
      LutHalf());
  const bool drawn =
      m_dvConvertBridge->PreparePlain(smoothed, plain, view, m_nWidth, m_nHeight, serial);
  LutDrawn(drawn, m_dvConvertBridge->LutApplied(), m_dvConvertBridge->LutFailed());
  // ... or the picture before it, drawn whole, where this one could not be (none: Kodi draws it)
  const dvbridge_gl_rect area{place.dstX + shiftX, place.dstY + shiftY, place.dstWidth,
                              place.dstHeight};
  const bool copied = m_dvConvertBridge->CopyConversion(into, m_nWidth, m_nHeight, limited, &area, shiftX, shiftY);
  Hdr10AdaptTimerMark(false);
  ++(!copied ? m_upscaleStats.notMapped : drawn ? m_upscaleStats.mapped : m_upscaleStats.kept);
  // its shaders failed on this GPU: the bridge drew the picture without them; the renderer goes on in
  // Kodi's way from the next picture (CLinuxRendererGLES::WantsUpscale())
  if (m_dvConvertBridge->UpscalerFailed())
    DisableUpscaler("libplacebo could not draw its shaders on this GPU");
  const auto now = std::chrono::steady_clock::now();
  UpscaleStatsLog(false, now);
  ConversionPassTimes(false, now);
  if (!copied)
    return -1;
  m_conversionCopied = true;
  if (drawn && m_gpuPower && (serial == 0 || serial != m_gpuPowerSerial))
  {
    m_gpuPowerSerial = serial;
    m_gpuPower->Drawn(GPUPOWER::Drawing::MAPPING);
  }
  return drawn ? 1 : 0;
}

// Hades: the 3D LUT of the display (DisplayLut.h)

DISPLAY_LUT::Output CWinSystemGbmGLESContext::ConversionLutOutput() const
{
  // what the conversion bridge draws now goes out as: mapped to SDR, mapped to the display as HDR10, or HDR10 that
  // the display maps itself (m_dvConvertMapping, as the output was told when the renderer was configured)
  if (!m_dvConvertMapping.enabled)
    return DISPLAY_LUT::Output::HDR_DISPLAY_MAPS;
  return m_dvConvertMapping.target == DVBRIDGE_HDR10_TARGET_SDR ? DISPLAY_LUT::Output::SDR_MAPPED
                                                                : DISPLAY_LUT::Output::HDR_MAPPED;
}

KODI::PICTURE_EXTRAS::Primaries CWinSystemGbmGLESContext::ConversionPrimaries() const
{
  using KODI::PICTURE_EXTRAS::Primaries;
  if (!m_dvConvertMapping.enabled || m_dvConvertMapping.target != DVBRIDGE_HDR10_TARGET_SDR)
    return Primaries::BT2020;
  switch (ConversionSdrGamut())
  {
    case DISPLAY_LUT::GAMUT_BT2020:
      return Primaries::BT2020;
    case DISPLAY_LUT::GAMUT_P3_D65:
      return Primaries::P3_D65;
    default:
      return Primaries::BT709;
  }
}

DISPLAY_LUT::Gamut CWinSystemGbmGLESContext::ConversionSdrGamut() const
{
  // (the container of HDR mapped to SDR: videoscreen.hadessdrhdrgamut, as the mapping took it)
  switch (m_dvConvertMapping.gamut)
  {
    case DVBRIDGE_HDR10_GAMUT_BT2020:
      return DISPLAY_LUT::GAMUT_BT2020;
    case DVBRIDGE_HDR10_GAMUT_P3_D65:
      return DISPLAY_LUT::GAMUT_P3_D65;
    default:
      return DISPLAY_LUT::GAMUT_BT709;
  }
}

std::shared_ptr<dvbridge_lut> CWinSystemGbmGLESContext::ReadLutFile(const std::string& path,
                                                                     int range,
                                                                     std::string& why)
{
  // (on the loader's thread: CLutLoader)
  dvbridge_lut* lut = nullptr;
  XFILE::CFile file;
  std::vector<uint8_t> data;
  struct __stat64 st{};
  if (XFILE::CFile::Stat(path, &st) != 0 || st.st_size <= 0)
    why = "the file is not there, or is empty";
  else if (static_cast<uint64_t>(st.st_size) > DVBRIDGE_LUT_MAX_BYTES)
    why = StringUtils::Format("the file is larger than {} MB", DVBRIDGE_LUT_MAX_BYTES >> 20);
  else if (file.LoadFile(path, data) < 0 || data.empty())
    why = "the file could not be read";
  else
  {
    char said[256] = {};
    const dvbridge_lut_range values = range == 1 ? dvbridge_lut_range{16.0f, 235.0f} : dvbridge_lut_range{0.0f, 255.0f};
    lut = dvbridge_lut_parse(data.data(), data.size(), path.c_str(), values, said, sizeof(said));
    // (nor one that would leave no picture to be seen, whatever it was made for)
    if (lut && !dvbridge_lut_shows(lut, said, sizeof(said)))
      dvbridge_lut_free(&lut);
    if (!lut)
      why = said;
  }
  // (the bytes of the file go now: only the converted table is kept)
  std::vector<uint8_t>().swap(data);
  if (!lut)
    return nullptr;
  return std::shared_ptr<dvbridge_lut>(lut, [](dvbridge_lut* table) { dvbridge_lut_free(&table); });
}

void CWinSystemGbmGLESContext::LutReadSay(const std::string& path, int range, const dvbridge_lut& lut, double ms)
{
  // (Hades: a 1D LUT alone, or one before the 3D table)
  const std::string table =
      lut.curve_only
          ? StringUtils::Format("a 1D LUT of {} points a channel (the gamut of the output does not matter to it)",
                                lut.curve_size)
      : lut.curve_size
          ? StringUtils::Format("{} points a side, after a 1D LUT (shaper) of {} points", lut.size, lut.curve_size)
          : StringUtils::Format("{} points a side", lut.size);
  CLog::Log(LOGINFO,
            "3D LUT: {} read in {:.0f} ms (off the render thread): {}, {}{}{}{}, input {:.0f}-{:.0f}{}, "
            "output {:.0f}-{:.0f}, made for {} in {}{}",
            path, ms, dvbridge_lut_format_name(lut.format), table,
            lut.title[0] ? StringUtils::Format(", '{}'", lut.title) : std::string(),
            lut.shaper_two ? ", Nuke's shaper" : "",
            lut.tv_encoding ? ", made in the levels of video (its values are not encoded)" : "", lut.in.lo,
            lut.in.hi,
            lut.range_declared ? " (as the file says)" : (range == 1 ? " (the setting: video levels)" : " (the setting: full)"),
            lut.out.lo, lut.out.hi, dvbridge_lut_signal_name(lut.signal), dvbridge_lut_gamut_name(lut.gamut),
            lut.signal == DVBRIDGE_LUT_SIGNAL_UNKNOWN ? " (the file does not say: the kind it is chosen for)" : "");
}

const dvbridge_lut_chain* CWinSystemGbmGLESContext::LutFor(DISPLAY_LUT::Output output,
                                                           DISPLAY_LUT::Gamut sdrOutput,
                                                           unsigned int video)
{
  using namespace DISPLAY_LUT;
  if (const auto measured = MeasureFor(output))
    return *measured;
  const auto now = std::chrono::steady_clock::now();
  const auto given = [this]() { return dvbridge_lut_chain_empty(&m_handChain) ? nullptr : &m_handChain; };
  // (the mapping that makes the picture, where one does: the light that its steps work on)
  const dvbridge_hdr10_mapping* mapping =
      output == Output::DV_LOW_LATENCY                                  ? &m_dvLowLatencyMapping
      : output == Output::HDR_MAPPED || output == Output::SDR_MAPPED    ? &m_dvConvertMapping
                                                                        : nullptr;
  const unsigned int changes = m_handChanges.load(std::memory_order_relaxed);
  {
    // (decided again twice a second at most for the same output: the settings and the display are read then; and at
    // once where a value of the picture by hand changed: it is looked at while it is moved)
    std::unique_lock lock(m_lutLock);
    // (not while a LUT is read: it is looked for in every frame, and taken as soon as it is there)
    if (m_lutNow.made && m_lutNow.output == output && m_lutNow.why != Reason::LOADING &&
        m_handNow.greysWhy != Reason::LOADING && m_handSeen == changes && m_handVideo == video &&
        (!mapping || dvbridge_hdr10_mapping_same(mapping, &m_handMapping)) &&
        now - m_lutNow.when < std::chrono::milliseconds(500))
      return given();
  }
  const Take take = TakeOf(output);
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  LutDecision d;
  d.made = true;
  d.output = output;
  d.when = now;
  d.key = DisplayLutKey();
  HandDecision hand;
  dvbridge_lut_chain chain{};
  const bool on = settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESLUT3D) &&
                  settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESLUT3D);
  if (on && output != Output::NONE)
    d.path = DisplayLutPath(take.kind, settings->GetString(take.kind == Kind::SDR
                                                               ? CSettings::SETTING_VIDEOSCREEN_HADESLUT3DSDR
                                                               : CSettings::SETTING_VIDEOSCREEN_HADESLUT3DHDR));
  // (whatever goes, the bridges let go of it before)
  const auto letGo = [this]()
  {
    m_handChain = {};
    if (m_dvBridge)
      m_dvBridge->SetLuts(nullptr);
    if (m_dvConvertBridge)
      m_dvConvertBridge->SetLuts(nullptr);
  };
  // (the LUTs read are let go while the setting is off: a madVR LUT is 200 MB of floats; one being read is let go of
  // when it ends)
  if (!on && m_lutLoader && (!m_lutAsked[0].path.empty() || !m_lutAsked[1].path.empty()))
  {
    letGo();
    for (int kind = 0; kind < 2; ++kind)
    {
      m_lutLoader->Drop(kind);
      m_lutAsked[kind] = {};
    }
    CLog::Log(LOGINFO, "3D LUT: turned off; the LUTs read are let go");
  }
  const int range = settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESLUT3DRANGE)
                        ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESLUT3DRANGE)
                        : 0;
  // a file of the display (slot: its place in the loader): its table, or why there is none
  const auto file = [&](int slot, const std::string& path, const char* what, std::string& detail,
                        Reason& why) -> const dvbridge_lut*
  {
    // (the bridges let go of the LUT that is replaced, before it goes: they are given the new one, or none, as they
    // draw)
    if (m_lutAsked[slot].path != path || m_lutAsked[slot].range != range)
    {
      letGo();
      m_lutAsked[slot] = {path, range};
    }
    if (!m_lutLoader)
      m_lutLoader = std::make_unique<CLutLoader<dvbridge_lut>>(&CWinSystemGbmGLESContext::ReadLutFile,
                                                               static_cast<int>(std::size(m_lutAsked)));
    // read and converted off the render thread: the picture goes without it until it is there
    const auto got = m_lutLoader->Want(slot, path, range);
    if (got.state == CLutLoader<dvbridge_lut>::State::LOADING)
      why = Reason::LOADING;
    else if (!got.table)
    {
      if (got.fresh)
        CLog::Log(LOGWARNING, "{}: {} could not be read: {}", what, path, got.why);
      why = Reason::UNREADABLE;
      detail = got.why;
    }
    else
    {
      if (got.fresh)
        LutReadSay(path, range, *got.table, got.ms);
      why = Reason::NONE;
      return got.table.get();
    }
    return nullptr;
  };
  if (!on || d.path.empty() || output == Output::NONE)
    d.why = Reason::OFF;
  else if (!take.lut)
    d.why = take.why;
  else if (const dvbridge_lut* lut =
               file(static_cast<int>(take.kind), d.path, "3D LUT", d.detail, d.why))
  {
    d.why = Fits(take.kind, lut->signal, lut->gamut,
                 GamutOfSetting(settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESLUT3DSDRGAMUT)), sdrOutput,
                 &d.detail, lut->curve_only);
    if (d.why == Reason::NONE)
    {
      d.why = Reason::APPLIED;
      chain.part[DVBRIDGE_LUT_PART_FILE] = lut;
    }
  }
  // Hades (3.0): and the rest of the picture by hand (PictureByHandKodi.h): the display's, where the picture goes out as
  // the kind that the display was adjusted for; the film's own colour, wherever Hades has the picture in its hands
  hand.output = output;
  hand.made = true;
  const int greysSlot = 2 + static_cast<int>(take.kind);
  hand.greys = BY_HAND::Greys(take.kind);
  dvbridge_fine fine = BY_HAND::Fine(take.kind, &hand.fineBad);
  hand.fine = !dvbridge_fine_neutral(&fine);
  dvbridge_colour colour = BY_HAND::Colour(video);
  hand.colour = !dvbridge_colour_neutral(&colour);
  hand.greysWhy = hand.greys.empty() ? Reason::OFF : take.why;
  if (hand.greys.empty() && m_lutLoader && !m_lutAsked[greysSlot].path.empty())
  {
    letGo();
    m_lutLoader->Drop(greysSlot);
    m_lutAsked[greysSlot] = {};
  }
  if (take.lut && !hand.greys.empty())
    if (const dvbridge_lut* greys = file(greysSlot, hand.greys, "Greys of the display", hand.greysDetail, hand.greysWhy))
    {
      // (one of a 3D table is no table of greys: it goes as the 3D LUT; and one of the other kind of picture)
      if (!greys->curve_only)
      {
        hand.greysWhy = Reason::OTHER_KIND;
        hand.greysDetail = "it is a 3D LUT, not a curve of each channel";
      }
      else
        hand.greysWhy = Fits(take.kind, greys->signal, DISPLAY_LUT::GAMUT_UNKNOWN, sdrOutput, sdrOutput,
                             &hand.greysDetail, true);
      if (hand.greysWhy == Reason::NONE)
      {
        hand.greysWhy = Reason::APPLIED;
        chain.part[DVBRIDGE_LUT_PART_GREYS] = greys;
      }
    }
  // ... and what is to be said of each part of it (HandNow())
  hand.facts = HandFacts(d, hand, mapping && mapping->enabled, video);
  for (const auto part : {BY_HAND::Part::GREYS, BY_HAND::Part::COLOURS, BY_HAND::Part::CURVE})
    hand.why[static_cast<size_t>(part)] = HandWhy(part, hand, video);
  if (!take.lut)
    dvbridge_fine_centre(&fine);
  // (what is shown in 3D, for the glasses: of the film, so an SDR one that goes out inside HDR has it too)
  const int raised = take.lut || output == Output::SDR_IN_HDR ? BY_HAND::BrighterIn3D(video) : 0;
  BY_HAND::RaiseFor3D(fine, raised);
  if ((!take.lut && output != Output::SDR_IN_HDR) || m_handColourOut)
    colour = {};
  if (!dvbridge_fine_neutral(&fine) || !dvbridge_colour_neutral(&colour) || m_handSteps.Fine() || m_handSteps.Colour())
  {
    const BY_HAND::Signal signal =
        mapping && mapping->enabled ? BY_HAND::SignalOf(*mapping) : BY_HAND::SignalOfSdr(sdrOutput);
    if (!m_handSteps.Are(fine, colour, signal))
    {
      letGo();
      m_handSteps.Make(fine, colour, signal);
      const std::string fineText = BY_HAND::FineText(fine);
      const std::string colourText = BY_HAND::ColourText(colour);
      CLog::Log(LOGINFO, "Picture by hand: on the picture as it goes out: the fine adjustment of {}: {}{}; its colour: {}",
                take.kind == Kind::SDR ? "SDR" : "HDR", fineText.empty() ? "none" : fineText,
                raised ? StringUtils::Format(" (its midtones raised for 3D, {} %)", raised) : std::string(),
                colourText.empty() ? "as it is" : colourText);
    }
    chain.part[DVBRIDGE_LUT_PART_FINE] = m_handSteps.Fine();
    chain.part[DVBRIDGE_LUT_PART_COLOUR] = m_handSteps.Colour();
  }
  m_handChain = chain;
  m_handSeen = changes;
  m_handVideo = video;
  m_handMapping = mapping ? *mapping : dvbridge_hdr10_mapping{};
  std::unique_lock lock(m_lutLock);
  m_lutNow = d;
  // (what the last picture had is not known again until the next one is drawn)
  hand.applied = m_handNow.applied && m_handNow.output == output;
  hand.failed = m_handNow.failed && m_handNow.output == output;
  m_handNow = std::move(hand);
  return given();
}

void CWinSystemGbmGLESContext::Measure(std::shared_ptr<const MEASURE::Picture> picture)
{
  m_measuringHdr = picture && picture->hdr;
  {
    std::unique_lock lock(m_measureLock);
    if (!picture || !m_measure || picture->hdr != m_measure->hdr)
      m_measureTold = {};
    m_measure = std::move(picture);
    m_measuring = m_measure != nullptr;
  }
  // (what LutFor() decided before is not that of now)
  m_handChanges.fetch_add(1, std::memory_order_relaxed);
}

CWinSystemGbmGLESContext::Measured CWinSystemGbmGLESContext::MeasuredNow() const
{
  std::unique_lock lock(m_measureLock);
  return m_measureTold;
}

std::optional<const dvbridge_lut_chain*> CWinSystemGbmGLESContext::MeasureFor(DISPLAY_LUT::Output output)
{
  if (!m_measuring && !m_measureGiven)
    return std::nullopt;
  std::shared_ptr<const MEASURE::Picture> picture;
  {
    std::unique_lock lock(m_measureLock);
    picture = m_measure;
  }
  if (picture != m_measureGiven)
  {
    // (the bridges let go of the one of before, before it goes; and what the user's settings give is decided again)
    m_handChain = {};
    m_measureChain = {};
    if (m_dvBridge)
      m_dvBridge->SetLuts(nullptr);
    if (m_dvConvertBridge)
      m_dvConvertBridge->SetLuts(nullptr);
    m_measureGiven = picture;
    std::unique_lock lock(m_lutLock);
    m_lutNow = {};
    m_handNow = {};
  }
  if (!picture)
  {
    m_measureWindow.reset();
    return std::nullopt;
  }
  const DISPLAY_LUT::Take take = DISPLAY_LUT::TakeOf(output);
  const bool kind = (take.kind == DISPLAY_LUT::Kind::HDR) == picture->hdr;
  {
    std::unique_lock lock(m_measureLock);
    m_measureTold.why = !take.lut ? take.why : kind ? DISPLAY_LUT::Reason::NONE : DISPLAY_LUT::Reason::OTHER_KIND;
  }
  if (!m_measureWindow)
    m_measureWindow = MEASURE::MakeWindow();
  if (!take.lut || !kind || !m_measureWindow)
    return nullptr;
  MEASURE::PlaceWindow(*m_measureWindow, picture->patch, m_nWidth, m_nHeight);
  MEASURE::ChainOf(*picture, *m_measureWindow, m_measureChain);
  return &m_measureChain;
}

void CWinSystemGbmGLESContext::MeasurePresented()
{
  if (const unsigned int drawn = std::exchange(m_measureDrawn, 0))
  {
    std::unique_lock lock(m_measureLock);
    m_measureTold.number = drawn;
  }
}

BY_HAND::Facts CWinSystemGbmGLESContext::HandFacts(const LutDecision& file,
                                                   const HandDecision& hand,
                                                   bool mapped,
                                                   unsigned int video) const
{
  using namespace BY_HAND;
  using DISPLAY_LUT::Output;
  using DISPLAY_LUT::Reason;
  Facts facts;
  switch (hand.output)
  {
    case Output::NONE:
      facts.way = Way::NONE;
      break;
    case Output::DV_TV_LED:
    case Output::HDR_DISPLAY_MAPS:
    case Output::KODI_HDR:
      facts.way = Way::TV;
      break;
    case Output::PRIME:
      facts.way = Way::PRIME;
      break;
    case Output::SDR_IN_HDR:
      facts.way = Way::SDR_IN_HDR;
      break;
    default:
      facts.way = mapped ? Way::MAPPED : Way::AS_IT_IS;
      break;
  }
  const auto of = [&facts](Part part) -> Facts::One& { return facts.parts[static_cast<size_t>(part)]; };
  const auto unusable = [](Reason why) { return why == Reason::OTHER_KIND || why == Reason::UNREADABLE; };
  of(Part::FINE) = {hand.fine || hand.fineBad, hand.fineBad, false};
  of(Part::FILE) = {file.why != Reason::OFF && !file.path.empty(), unusable(file.why), file.why == Reason::LOADING};
  of(Part::GREYS) = {!hand.greys.empty(), unusable(hand.greysWhy), hand.greysWhy == Reason::LOADING};
  bool bad = false;
  const bool colours = DisplayColours(&bad).has_value();
  of(Part::COLOURS) = {colours || bad, bad || !ColoursWhy().empty(), false};
  bool missing = false;
  const dvbridge_shape shape = Shape(video, nullptr, &missing);
  of(Part::CURVE) = {missing || !dvbridge_shape_neutral(&shape), missing, false};
  const Speeds speeds = SceneSpeeds(video);
  of(Part::SPEED).set = speeds.rise > 0.0f || speeds.fall > 0.0f;
  of(Part::BLACK).set = RaisedBlack(video);
  facts.native = hand.output == Output::DV_TV_LED;
  of(Part::PEAK).set = FilmPeak(video) > 0.0f;
  of(Part::COLOUR).set = hand.colour;
  facts.colourOut = m_handColourOut;
  facts.hdr10 = m_handHdr10 == video && video != 0;
  facts.measured = m_handMeasured == video && video != 0;
  return facts;
}

std::string CWinSystemGbmGLESContext::HandWhy(BY_HAND::Part part, const HandDecision& hand, unsigned int video) const
{
  if (!hand.facts.parts[static_cast<size_t>(part)].bad)
    return {};
  switch (part)
  {
    case BY_HAND::Part::GREYS:
      return hand.greysDetail;
    case BY_HAND::Part::COLOURS:
      return BY_HAND::ColoursWhy();
    case BY_HAND::Part::CURVE:
      return "the curve that was chosen is not among those that are kept";
    default:
      return {};
  }
}

std::optional<uint32_t> CWinSystemGbmGLESContext::PictureByHandRefused() const
{
  using namespace BY_HAND;
  std::unique_lock lock(m_lutLock);
  if (!m_handNow.made)
    return {};
  // (as if there were something to apply: it goes where the film's own colour does)
  Facts facts = m_handNow.facts;
  facts.parts[static_cast<size_t>(Part::COLOUR)] = {true, false, false};
  facts.colourOut = false;
  facts.steps = true;
  facts.failed = m_handNow.failed;
  const State state = StateOf(Part::COLOUR, facts);
  return state == State::APPLIED || state == State::NO_VIDEO ? std::nullopt
                                                             : std::optional<uint32_t>(StateWord(state));
}

std::array<CWinSystemGbmGLESContext::HandTold, BY_HAND::PARTS> CWinSystemGbmGLESContext::HandNow() const
{
  using namespace BY_HAND;
  using DISPLAY_LUT::Reason;
  std::array<HandTold, PARTS> told;
  std::unique_lock lock(m_lutLock);
  Facts facts = m_handNow.facts;
  std::array<std::string, PARTS> why = m_handNow.why;
  if (!m_handNow.made)
  {
    // (no video: what is set, for the page and the settings to say that it waits for one)
    lock.unlock();
    HandDecision hand;
    for (const auto kind : {DISPLAY_LUT::Kind::SDR, DISPLAY_LUT::Kind::HDR})
    {
      bool bad = false;
      const dvbridge_fine fine = Fine(kind, &bad);
      hand.fine = hand.fine || !dvbridge_fine_neutral(&fine);
      hand.fineBad = hand.fineBad || bad;
      hand.greys += Greys(kind);
    }
    const dvbridge_colour colour = Colour(KODI::SETTINGS::PROFILES::SETTINGS_SAVED);
    hand.colour = !dvbridge_colour_neutral(&colour);
    facts = HandFacts({}, hand, false, KODI::SETTINGS::PROFILES::SETTINGS_SAVED);
  }
  else
  {
    facts.steps = m_handNow.applied;
    facts.failed = m_handNow.failed;
    // (the 3D LUT says its own, which the last picture can have changed: LutDrawn())
    const size_t file = static_cast<size_t>(Part::FILE);
    facts.parts[file].loading = m_lutNow.why == Reason::LOADING;
    facts.failed = facts.failed || m_lutNow.why == Reason::GPU_FAILED;
    why[file] = m_lutNow.detail;
  }
  // (what changes with no change of the settings of the picture)
  facts.parts[static_cast<size_t>(Part::SCREEN)].set =
      CServiceBroker::GetWinSystem()->GetGfxContext().GetScreenShape().Any();
  facts.fit = m_dvFit.load(std::memory_order_relaxed);
  facts.black = m_filmBlackNow.load(std::memory_order_relaxed);
  for (int part = 0; part < PARTS; ++part)
  {
    const State state = StateOf(static_cast<Part>(part), facts);
    told[part].state = state;
    if (state == State::NOT_USABLE)
      told[part].detail = why[part];
  }
  return told;
}

std::optional<HADES_SCOPES::CurveLight> CWinSystemGbmGLESContext::LightOfCurve()
{
  using KODI::SETTINGS::PROFILES::COMPARE::Route;
  const float own = std::exchange(m_sceneOwnLight, -1.0f);
  const Route route = PictureProfileRoute();
  const bool plain = route == Route::HDR_AS_SDR || route == Route::HDR10_ADAPTED;
  if (!plain && route != Route::DV_LOW_LATENCY && route != Route::DV_AS_SDR && route != Route::DV_AS_HDR10)
    return {};
  const auto* bridge = route == Route::DV_LOW_LATENCY ? m_dvBridge.get() : m_dvConvertBridge.get();
  HADES_SCOPES::CurveLight light;
  if (plain && own >= 0.0f)
    light.film = static_cast<float>(dvbridge_pq_nits(static_cast<double>(own)));
  dvbridge_curve of{};
  std::vector<float> shown;
  if (!bridge || !bridge->Curve(nullptr, 0.0f, {std::max(light.film, 0.0f)}, shown, &of))
    return {};
  if (light.film >= 0.0f)
    light.shown = shown.front();
  light.counted = of.brightest;
  return light;
}

std::optional<CWinSystemGbmGLESContext::HandCurves> CWinSystemGbmGLESContext::HandLines(
    const std::vector<float>& film, float ofPeak, const std::vector<KODI::SETTINGS::PROFILES::Profile>& profiles) const
{
  using KODI::SETTINGS::PROFILES::COMPARE::Route;
  const Route route = PictureProfileRoute();
  const bool lowLatency = route == Route::DV_LOW_LATENCY;
  if (!lowLatency && route != Route::HDR_AS_SDR && route != Route::HDR10_ADAPTED && route != Route::DV_AS_SDR &&
      route != Route::DV_AS_HDR10)
    return {};
  const auto* bridge = lowLatency ? m_dvBridge.get() : m_dvConvertBridge.get();
  const dvbridge_hdr10_mapping& inUse = lowLatency ? m_dvLowLatencyMapping : m_dvConvertMapping;
  const MakeMapping& make = lowLatency ? m_dvLowLatencyMake : m_dvConvertMake;
  if (!bridge || !make || !inUse.enabled)
    return {};
  // (what was changed is in the picture from the next one: here, now)
  const auto made = [&, video = DVBRIDGE::VideoNumber()]
  {
    dvbridge_hdr10_mapping mapping = KODI::WINDOWING::GBM::MappingWithProfile(inUse, make(false, nullptr));
    // (and with the black of the film, as the picture has it: WithFilmBlack())
    if (video == m_filmBlackVideo && m_filmBlack.black > 0.0f && BY_HAND::RaisedBlack(video))
      mapping.shape.film_black = m_filmBlack.black;
    return mapping;
  };
  const dvbridge_hdr10_mapping now = made();
  dvbridge_hdr10_mapping automatic = now;
  automatic.shape = {};
  HandCurves curves;
  curves.shape = now.shape;
  if (!bridge->Curve(&now, 0.0f, film, curves.now, &curves.of) || !bridge->Curve(&automatic, 0.0f, film, curves.automatic))
    return {};
  if (ofPeak > 0.0f && !curves.of.hlg && !bridge->Curve(&now, ofPeak, film, curves.other))
    curves.other.clear();
  for (const auto& profile : profiles)
  {
    const KODI::SETTINGS::PROFILES::CAsIf asIf(profile);
    const dvbridge_hdr10_mapping mapping = made();
    auto& line = curves.profiles.emplace_back();
    if (!bridge->Curve(&mapping, 0.0f, film, line))
      line.clear();
  }
  return curves;
}

std::string CWinSystemGbmGLESContext::HandLine() const
{
  using namespace BY_HAND;
  using DISPLAY_LUT::Reason;
  const auto told = HandNow();
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  std::string line;
  Reason without = Reason::NONE;
  // (why, in the words of the 3D LUT: one short line)
  const auto reason = [](State state)
  {
    return state == State::TV_MAPS          ? Reason::DISPLAY_MAPS
           : state == State::NO_SHADERS     ? Reason::PRIME_DECODER
           : state == State::DISPLAY_IN_HDR ? Reason::IN_HDR
           : state == State::GPU_FAILED     ? Reason::GPU_FAILED
           : state == State::NOT_USABLE     ? Reason::UNREADABLE
                                            : Reason::NONE;
  };
  for (const auto& [part, word] :
       {std::pair{Part::FINE, 66844}, std::pair{Part::GREYS, 66845}, std::pair{Part::COLOURS, 66846}})
  {
    const State state = told[static_cast<size_t>(part)].state;
    if (state == State::APPLIED)
      line += (line.empty() ? "" : ", ") + strings.Get(word);
    // (what is being read is there in a moment; an SDR video has no use for the display's colours: nothing to say)
    else if (without == Reason::NONE)
      without = reason(state);
  }
  return !line.empty() ? line : LutWords(without);
}

void CWinSystemGbmGLESContext::LutDrawn(bool drawn, bool applied, bool failed, bool pending)
{
  using DISPLAY_LUT::Reason;
  // Hades (3.0): a display is being measured: what it is asked for is on the picture once all of it is
  if (m_measureGiven)
  {
    if (!drawn)
      return;
    m_measureDrawn = applied && !failed && !pending ? m_measureGiven->number : 0;
    std::unique_lock lock(m_measureLock);
    m_measureTold.failed = failed;
    return;
  }
  LutDecision d;
  {
    std::unique_lock lock(m_lutLock);
    if (!drawn || !m_lutNow.made)
      return;
    // Hades (3.0): the steps besides the 3D LUT: those of now are on the picture where any is asked for
    m_handNow.applied = applied;
    m_handNow.failed = !applied && !pending && !dvbridge_lut_chain_empty(&m_handChain);
    // (Kodi's renderer still putting the table on the GPU, a part in each frame: loading, the picture without it)
    if (m_lutNow.why == Reason::APPLIED && pending && !failed)
    {
      m_lutNow.why = Reason::LOADING;
      m_lutNow.detail = "its table is being put on the GPU";
    }
    // (a LUT that the bridge did not apply is never said to be: a GPU that could not draw it, or a bridge that did
    // not take it)
    else if (m_lutNow.why == Reason::APPLIED && (failed || !applied))
    {
      m_lutNow.why = Reason::GPU_FAILED;
      m_lutNow.detail = failed ? "a render with it failed on this GPU; the picture is drawn without it"
                               : "the bridge did not apply it";
    }
    d = m_lutNow;
  }
  LutSay(d);
}

std::string CWinSystemGbmGLESContext::LutWords(DISPLAY_LUT::Reason why)
{
  using DISPLAY_LUT::Reason;
  switch (why)
  {
    case Reason::TV_LED:
      return CGUIUtils::GetHadesString(62814, 54814);
    case Reason::DISPLAY_MAPS:
      return CGUIUtils::GetHadesString(62815, 54815);
    case Reason::PRIME_DECODER:
      return CGUIUtils::GetHadesString(62816, 54816);
    case Reason::OTHER_KIND:
      return CGUIUtils::GetHadesString(62817, 54817);
    case Reason::UNREADABLE:
      return CGUIUtils::GetHadesString(62818, 54818);
    case Reason::GPU_FAILED:
      return CGUIUtils::GetHadesString(62819, 54819);
    case Reason::LOADING:
      return CGUIUtils::GetHadesString(62821, 54821);
    case Reason::IN_HDR:
      return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(66848);
    default:
      return {};
  }
}

void CWinSystemGbmGLESContext::LutSay(const LutDecision& d)
{
  using namespace DISPLAY_LUT;
  if (d.why == Reason::OFF || d.why == Reason::NONE)
  {
    m_lutTold.clear();
    return;
  }
  static const char* const outputs[] = {"no video", "HDR or Dolby Vision mapped to SDR", "an SDR video drawn by the bridge",
                                        "HDR mapped to the display", "Dolby Vision Low-Latency",
                                        "native Dolby Vision (TV-led)", "HDR that the display maps itself",
                                        "an SDR picture drawn by Kodi's renderer",
                                        "HDR that Kodi's renderer passes through to the display",
                                        "a video of the DRM PRIME decoder",
                                        "an SDR picture that goes out inside HDR"};
  static const char* const reasons[] = {"", "applied", "off", "native Dolby Vision is mapped by the TV, and its tunnel is bit-exact",
                                        "the display maps this HDR itself, after anything the player does",
                                        "the DRM PRIME decoder (videoplayer.useprimedecoder) has its pictures drawn on a "
                                        "plane of the display or by a renderer of its own, without Kodi's video shaders, "
                                        "which apply the LUT",
                                        "the file was made for another kind of picture",
                                        "the file could not be read", "this GPU could not draw it",
                                        "it is being read, or its table put on the GPU: the picture goes without it "
                                        "until it is ready",
                                        "the display is in HDR, and it is a LUT of its SDR"};
  static_assert(sizeof(outputs) / sizeof(*outputs) == static_cast<size_t>(Output::SDR_IN_HDR) + 1 &&
                    sizeof(reasons) / sizeof(*reasons) == static_cast<size_t>(Reason::IN_HDR) + 1,
                "a text for each output and reason of DisplayLut.h");
  const std::string told = StringUtils::Format("{}|{}|{}|{}", d.path, static_cast<int>(d.why),
                                               static_cast<int>(d.output), d.key);
  if (told == m_lutTold)
    return;
  m_lutTold = told;
  const Kind kind = TakeOf(d.output).kind;
  if (d.why == Reason::APPLIED)
    CLog::Log(LOGINFO, "3D LUT: {} applied, the display's LUT for {} ({}), to {}", d.path,
              kind == Kind::SDR ? "SDR" : "HDR", d.key.empty() ? "a display not known by its EDID" : d.key,
              outputs[static_cast<int>(d.output)]);
  else
    CLog::Log(d.why == Reason::OTHER_KIND || d.why == Reason::UNREADABLE || d.why == Reason::GPU_FAILED ? LOGWARNING
                                                                                                        : LOGINFO,
              "3D LUT: {}, the display's LUT for {} ({}), not applied to {}: {}{}{}", d.path,
              kind == Kind::SDR ? "SDR" : "HDR", d.key.empty() ? "a display not known by its EDID" : d.key,
              outputs[static_cast<int>(d.output)], reasons[static_cast<int>(d.why)], d.detail.empty() ? "" : ": ",
              d.detail);
  // a LUT that is chosen and cannot be applied for a fault (not by design): said on the screen, once
  if ((d.why == Reason::OTHER_KIND || d.why == Reason::UNREADABLE || d.why == Reason::GPU_FAILED) &&
      m_lutNoticed.insert(d.path + '|' + std::to_string(static_cast<int>(d.why))).second)
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning, CGUIUtils::GetHadesString(62813, 54813),
                                          FileName(d.path) + ": " + LutWords(d.why), 8000, false);
  // a video of the DRM PRIME decoder, which no pass of Kodi's video shaders draws: the user is offered to turn that
  // decoder off (once a run of Kodi; posted: the question blocks, and a frame is not the place for it)
  if (d.why == Reason::PRIME_DECODER && !m_lutPrimeAsked.exchange(true))
  {
    if (const auto messenger = CServiceBroker::GetAppMessenger())
    {
      struct Call
      {
        KODI::MESSAGING::ThreadMessageCallback message;
      };
      auto* call = new Call{};
      call->message.userptr = call;
      // (Hades: freed if Kodi stops before it is run)
      call->message.discard = [](void* data) { delete static_cast<Call*>(data); };
      call->message.callback = [](void* data)
      {
        std::unique_ptr<Call> owned(static_cast<Call*>(data));
        if (auto* gbm = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem()))
          gbm->LutAskPrime();
      };
      messenger->PostMsg(TMSG_CALLBACK, -1, -1, &call->message);
    }
  }
}

void CWinSystemGbmGLESContext::LutAskPrime()
{
  namespace HELPERS = KODI::MESSAGING::HELPERS;
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (g_application.IsStopping() || !settings ||
      !settings->GetBool(CSettings::SETTING_VIDEOPLAYER_USEPRIMEDECODER))
    return;
  CLog::Log(LOGINFO, "3D LUT: the user is asked whether to turn the DRM PRIME decoder off, so that Kodi's renderer "
                     "draws the videos and applies the LUT");
  // (the default button is "No": a dialog that something else closes answers no, and the setting is left as it is)
  const HELPERS::DialogResponse answer = HELPERS::ShowYesNoDialogText(
      CVariant{CGUIUtils::GetHadesString(62813, 54813)}, CVariant{CGUIUtils::GetHadesString(62820, 54820)});
  if (answer != HELPERS::DialogResponse::CHOICE_YES)
  {
    CLog::Log(LOGINFO, "3D LUT: the DRM PRIME decoder is left on (the user said no); the LUT is not applied to its "
                       "videos");
    return;
  }
  settings->SetBool(CSettings::SETTING_VIDEOPLAYER_USEPRIMEDECODER, false);
  settings->Save();
  CLog::Log(LOGINFO, "3D LUT: the DRM PRIME decoder is turned off (videoplayer.useprimedecoder), as the user asked: "
                     "from the next video Kodi's renderer draws the videos and applies the LUT");
}

bool CWinSystemGbmGLESContext::OutputTakesSdrAdjustment() const
{
  using namespace DISPLAY_LUT;
  std::unique_lock lock(m_lutLock);
  if (m_lutNow.made && m_lutNow.output != Output::NONE && m_lutNow.output != Output::SDR_IN_HDR)
    return TakeOf(m_lutNow.output).kind == Kind::SDR;
  lock.unlock();
  return !const_cast<CWinSystemGbmGLESContext*>(this)->IsHDRDisplay();
}

void CWinSystemGbmGLESContext::ShowLutHalf(std::chrono::milliseconds lasts)
{
  m_lutHalfUntil = lasts.count() > 0 ? (std::chrono::steady_clock::now() + lasts).time_since_epoch().count() : 0;
}

bool CWinSystemGbmGLESContext::LutHalf() const
{
  const int64_t until = m_lutHalfUntil;
  return until && std::chrono::steady_clock::now().time_since_epoch().count() < until;
}

CWinSystemGbmGLESContext::LutTold CWinSystemGbmGLESContext::LutNow() const
{
  std::unique_lock lock(m_lutLock);
  return {m_lutNow.made, DISPLAY_LUT::TakeOf(m_lutNow.output).kind, m_lutNow.why, m_lutNow.path, m_lutNow.detail};
}

std::string CWinSystemGbmGLESContext::LutLine()
{
  using namespace DISPLAY_LUT;
  LutDecision d;
  {
    std::unique_lock lock(m_lutLock);
    d = m_lutNow;
  }
  // (every renderer of a video decides on the LUT as it draws its first picture, or says why it does not apply it:
  // the bridges, Kodi's own and the DRM PRIME decoder's; before that, nothing is to be said yet)
  if (!d.made)
    return {};
  // (3.0: a file and what is set by hand in one line, where both correct the display: LINE_NAME)
  bool besides = false;
  const auto told = HandNow();
  for (const auto part : {BY_HAND::Part::FINE, BY_HAND::Part::GREYS, BY_HAND::Part::COLOURS})
    besides = besides || told[static_cast<size_t>(part)].state == BY_HAND::State::APPLIED;
  return Line(d.path, d.why, LutWords(d.why),
              besides ? CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(66847) : "");
}

void CWinSystemGbmGLESContext::ConversionPassTimes(
    bool end, std::chrono::steady_clock::time_point now)
{
  if (!m_dvConvertBridge)
    return;
  if (m_convPassesStart == std::chrono::steady_clock::time_point{})
    m_convPassesStart = now;
  if (!end && now - m_convPassesStart < std::chrono::seconds(10))
    return;
  m_convPassesStart = now;
  const auto passes = m_dvConvertBridge->TakePassTimes(CDVPassTimes::LOGGED);
  if (passes.empty())
    return;
  CLog::Log(LOGINFO,
            "DVBridge: pictures of the conversion bridge (Dolby Vision converted, HDR10 adapted to "
            "the display, the upscaler), {}{}",
            end ? "at the end" : "last 10 s",
            CDVPassTimes::Line(passes, m_dvConvertBridge->PassSampleEvery()));
  m_convPasses = CDVPassTimes::Compact(passes);
  m_convPassesAt = now;
}

void CWinSystemGbmGLESContext::ConversionTimesDisjoint()
{
  if (!m_dvConvertBridge || !m_dvConvertBridge->PassSampleEvery())
    return;
  // (a reader of its own: CGpuDisjoint)
  if (GpuDisjointLost(m_convPassesDisjoint))
    m_dvConvertBridge->PassTimesLost();
}

bool CWinSystemGbmGLESContext::KodiFlipsKnown() const
{
#if defined(EGL_ANDROID_native_fence_sync) && defined(EGL_KHR_fence_sync)
  // (the flip of each commit is read from its out-fence)
  return m_eglFence != nullptr;
#else
  return false;
#endif
}

void CWinSystemGbmGLESContext::KodiFlipTold(int64_t flipNs, bool carries)
{
  const KODI::CHROMA::CFlipChain::Outcome outcome = m_kodiFlips.Flipped(flipNs, DVRefreshPeriodMs(), carries);
  if (outcome.tag < 0)
    return;
  // (taken by the renderer with its next picture; the oldest go where none takes them)
  if (m_kodiFlipOutcomes.size() >= KODI_FLIPS_KEPT)
    m_kodiFlipOutcomes.erase(m_kodiFlipOutcomes.begin());
  m_kodiFlipOutcomes.push_back(outcome);
}

std::vector<KODI::CHROMA::CFlipChain::Outcome> CWinSystemGbmGLESContext::KodiFlipsTake()
{
  return std::exchange(m_kodiFlipOutcomes, {});
}

int CWinSystemGbmGLESContext::GpuTimestampBits()
{
  if (m_gpuTimestampBits >= 0)
    return m_gpuTimestampBits;
  m_gpuTimestampBits = 0;
#if defined(GL_TIMESTAMP_EXT) && defined(GL_QUERY_COUNTER_BITS_EXT)
  // (a GPU may give GL_EXT_disjoint_timer_query with timestamps of no bits: its queries then give no time)
  if (IsExtSupported("GL_EXT_disjoint_timer_query"))
  {
    if (const auto getQueryiv =
            reinterpret_cast<PFNGLGETQUERYIVEXTPROC>(eglGetProcAddress("glGetQueryivEXT")))
    {
      while (glGetError() != GL_NO_ERROR)
        ;
      GLint bits = 0;
      getQueryiv(GL_TIMESTAMP_EXT, GL_QUERY_COUNTER_BITS_EXT, &bits);
      m_gpuTimestampBits = glGetError() == GL_NO_ERROR ? std::max(0, static_cast<int>(bits)) : 0;
    }
  }
#endif
  CLog::Log(LOGINFO, "GPU timers: {}",
            m_gpuTimestampBits > 0 ? StringUtils::Format("timestamps of {} bits", m_gpuTimestampBits)
                                   : std::string("none: ") + GpuTimerAbsence());
  return m_gpuTimestampBits;
}

std::string CWinSystemGbmGLESContext::GpuTimerAbsence()
{
  if (!IsExtSupported("GL_EXT_disjoint_timer_query"))
    return "no GL_EXT_disjoint_timer_query";
  if (GpuTimestampBits() == 0)
    return "the GPU's timestamps have no bits (GL_QUERY_COUNTER_BITS_EXT 0)";
  return "no picture timed";
}

bool CWinSystemGbmGLESContext::GpuDisjointLost(CGpuDisjoint::Reader& reader)
{
  return m_gpuDisjoint.Lost(reader,
                            []
                            {
                              GLint disjoint = 0;
                              glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
                              return disjoint != 0;
                            });
}

void CWinSystemGbmGLESContext::UpscaleStatsLog(
    bool end, std::chrono::steady_clock::time_point now)
{
  auto& s = m_upscaleStats;
  if (s.start == std::chrono::steady_clock::time_point{})
    s.start = now;
  // (known already from its pictures in a row: KODI::UPSCALER::SlowRun)
  const auto slow = s.slow;
  if (!end && !slow.TooSlow() && now - s.start < std::chrono::seconds(10))
    return;
  const int method = m_upscaleMethod.load(std::memory_order_relaxed);
  const char* name = dvbridge_upscale_name(method);
  const double period = DVRefreshPeriodMs();
  bool confirm = false;
  bool again = false;
  // A single slow start followed by a pause can dominate a short set of
  // timings. Keep every measurement. Check one more window only when one
  // frame cost more than all others together and they kept up without it.
  // A second overload or a sustained one still stops the scaler here.
  const double limit = KODI::UPSCALER::LIMIT * period;
  const bool over = period > 0 && s.timed >= 24 && s.gpuSumMs / s.timed >= limit;
  const double rest = s.gpuSumMs - s.gpuMaxMs;
  const bool oneFrame =
      !end && !m_upscaleConfirmOverload && s.gpuMaxMs > rest && rest < limit * (s.timed - 1);
  // Hades: a higher clock of the GPU first, where it may do: before the upscaler, and before what goes before it
  bool waits = false;
  if (!end && method != 0 && (slow.TooSlow() || (over && (m_bridgeExtras.Any() || !oneFrame))))
  {
    using Then = KODI::CLOCK_FIRST::CHold::Then;
    const double average = slow.TooSlow() ? slow.gpuMs / slow.pictures : s.gpuSumMs / s.timed;
    const Then then = m_upscaleHold.Answered(
        ClockFirst(GPUPOWER::PaceReport::From::UPSCALER, true, true,
                   slow.TooSlow() ? 1.0 : m_upscalePace.lateBefore, average));
    if (then == Then::AGAIN)
      return;
    waits = then == Then::ANOTHER;
  }
  else if (!end && !over)
    m_upscaleHold.Reset();
  if (s.mapped || s.kept || s.notMapped)
  {
    // (its passes are in the line of the pictures of the conversion bridge: ConversionPassTimes())
    CLog::Log(
        LOGINFO,
        "DVBridge: pictures drawn with the upscaler {}, {}: {} drawn, {} shown again in place "
        "of one that could not be, {} not drawn; GPU time {} (refresh period {:.1f} ms)",
        name ? name : "(none)", end ? "at the end" : slow.TooSlow() ? "so far" : "last 10 s", s.mapped,
        s.kept, s.notMapped,
        s.timed ? StringUtils::Format("{:.1f} ms on average, {:.1f} at most, of {} timed",
                                      s.gpuSumMs / s.timed, s.gpuMaxMs, s.timed)
                : "not timed (" + GpuTimerAbsence() + ")",
        period);
    if (waits)
    {
      CLog::Log(LOGINFO, "DVBridge: its pictures take too long, and the clock of the GPU is low: a higher one is "
                         "tried before anything is taken from the picture");
      again = true;
    }
    // Hades: what the pictures have besides goes before the upscaler, one thing at a time and measured again after it
    else if (method != 0 && m_bridgeExtras.Any() && (slow.TooSlow() || over))
    {
      const std::string why = StringUtils::Format(
          "with the upscaler, {:.1f} ms of GPU time on average for a refresh of {:.1f} ms",
          s.gpuSumMs / std::max(s.timed, 1u), period);
      BridgeExtraTaken(*m_bridgeExtras.Take(), why);
      again = true;
    }
    else if (method != 0 && slow.TooSlow())
      DisableUpscaler(StringUtils::Format("{} pictures in a row took {:.1f} ms of GPU time on average, far "
                                          "too much for a refresh of {:.1f} ms",
                                          slow.pictures, slow.gpuMs / slow.pictures, period)
                          .c_str(),
                      true);
    else if (method != 0 && over)
    {
      confirm = oneFrame;
      if (confirm)
        CLog::Log(LOGINFO, "DVBridge: one frame dominated the upscaler timings, checking the next window");
      else
        DisableUpscaler(StringUtils::Format("its pictures took {:.1f} ms of GPU time on average, too "
                                            "much for a refresh of {:.1f} ms",
                                            s.gpuSumMs / s.timed, period)
                            .c_str(),
                        true);
    }
  }
  s = {};
  s.start = now;
  if (m_upscaleMethod.load(std::memory_order_relaxed) != 0 && !again)
    s.slow = slow; // (pictures in a row go on)
  m_upscaleConfirmOverload = confirm;
}

namespace
{
// Hades: a value of PQ in [0, 1] in cd/m2 (SMPTE ST 2084), for the log
double PqToNits(double pq)
{
  constexpr double m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625,
                   c3 = 18.6875;
  const double e = std::pow(std::clamp(pq, 0.0, 1.0), 1.0 / m2);
  return 10000.0 * std::pow(std::max(e - c1, 0.0) / (c2 - c3 * e), 1.0 / m1);
}
} // namespace

float CWinSystemGbmGLESContext::SceneLeaveOut() const
{
  // (or as the picture profile of the video of now gives it)
  const std::optional<int> profile = KODI::SETTINGS::PROFILES::Override(
      CSettings::SETTING_VIDEOSCREEN_HADESHDR10SPECKS, DVBRIDGE::VideoNumber());
  const bool specks = profile ? *profile != 0 : m_sceneSpecks.load(std::memory_order_relaxed);
  return specks ? DVBRIDGE_MEASURED_SPECKS : 0.0f;
}

void CWinSystemGbmGLESContext::SceneTrades(dvbridge_hdr10_mapping& mapping,
                                           unsigned int video,
                                           bool* profiled) const
{
  // the strengths of libplacebo's contrast recovery of videoscreen.hadeshdr10highlights: off, low,
  // medium (libplacebo's own in its high quality preset), high
  static constexpr float detail[] = {0.0f, 0.15f, 0.30f, 0.60f};
  // (or as the picture profile of the video gives them)
  const std::optional<int> brightnessOf =
      KODI::SETTINGS::PROFILES::Override(CSettings::SETTING_VIDEOSCREEN_HADESHDR10BRIGHTNESS, video);
  const int brightness = brightnessOf.value_or(m_sceneBrightness.load(std::memory_order_relaxed));
  const std::optional<int> highlightsOf =
      KODI::SETTINGS::PROFILES::Override(CSettings::SETTING_VIDEOSCREEN_HADESHDR10HIGHLIGHTS, video);
  const int highlights = highlightsOf.value_or(m_sceneHighlights.load(std::memory_order_relaxed));
  if (profiled && (brightnessOf || highlightsOf))
    *profiled = true;
  mapping.brightness = brightness >= DVBRIDGE_HDR10_BRIGHTNESS_MASTERED &&
                               brightness <= DVBRIDGE_HDR10_BRIGHTNESS_STOP
                           ? brightness
                           : DVBRIDGE_HDR10_BRIGHTNESS_MASTERED;
  mapping.highlight_detail =
      highlights > 0 && highlights < static_cast<int>(std::size(detail)) ? detail[highlights] : 0.0f;
}

bool CWinSystemGbmGLESContext::SceneMeasureReady()
{
  if (m_sceneRestart.exchange(false))
  {
    if (m_sceneTold && m_sceneMap.scenes)
      CLog::Log(
          LOGINFO,
          "DVBridge: HDR10 mapped by its own scene, as the video ended: {} scenes, {} pictures "
          "whose brightest rose within a scene, {} more a step toward a light measured ahead, {} "
          "pictures measured above the peak of the static metadata",
          m_sceneMap.scenes, m_sceneMap.rises, m_sceneMap.ramps, m_sceneMap.bounded);
    ++m_sceneEpoch;
    m_sceneSubmitted.clear();
    m_scenePts = DVD_NOPTS_VALUE;
    m_sceneFrames = m_sceneLate = 0;
    m_sceneTold = false;
    if (m_sceneMeasure)
      dvbridge_measure_reset(m_sceneMeasure.get());
    if (m_sceneMeasured)
      dvbridge_measured_reset(m_sceneMeasured.get(), false);
    dvbridge_scene_map_reset(&m_sceneMap);
    // (made again where the share of specks it leaves out changed: videoscreen.hadeshdr10specks)
    if (m_sceneMeasured && m_sceneMeasuredLeaveOut != SceneLeaveOut())
      m_sceneMeasured.reset();
    m_sceneBurntTold = false;
  }
  // (what is laid over the film, left out or not, also where that is changed while it plays: its scene starts again)
  const bool leaveBurnt = FilmNow(DVBRIDGE::VideoNumber()).leaveBurnt;
  if (m_sceneMeasured && m_sceneMeasuredBurnt != leaveBurnt)
    m_sceneMeasured.reset();
  if (!m_sceneMeasured)
  {
    // the average as measured: dovi_tool's floor is for the metadata of a Dolby Vision stream, not
    // for a mapping (the brightest keeps its floor of 2081 codes, about 100 cd/m2: the darkest scenes
    // are mapped as they are)
    dvbridge_measured_params params = dvbridge_measured_default_params;
    params.avg_floor = 0;
    // (and, where the user asked for it, the brightest specks of each picture left out)
    params.leave_out = SceneLeaveOut();
    m_sceneMeasuredLeaveOut = params.leave_out;
    // Hades (3.0): nor what is laid over the film: a subtitle burnt into it, and the bars of a scene that has them
    params.leave_burnt = m_sceneMeasuredBurnt = leaveBurnt;
    m_sceneMeasured.reset(dvbridge_measured_create(&params));
    dvbridge_scene_map_reset(&m_sceneMap);
  }
  if (!m_sceneMeasure && !m_sceneMeasureFailed)
  {
    m_sceneMeasure.reset(dvbridge_measure_create());
    if (!m_sceneMeasure)
    {
      m_sceneMeasureFailed = true;
      CLog::Log(LOGWARNING, "DVBridge: HDR10 mapped by its own scene: the measurement of its "
                            "pictures could not be set up: they are mapped by the static metadata "
                            "of the video, as without the setting");
    }
  }
  return m_sceneMeasure && m_sceneMeasured;
}

void CWinSystemGbmGLESContext::SceneMeasurePicture(const CDVBridgeGLES::Layer& layer)
{
  if (layer.layout != DVBRIDGE_P010 || !SceneMeasureReady())
    return;
  if (std::find(m_sceneSubmitted.begin(), m_sceneSubmitted.end(), layer.pts) !=
      m_sceneSubmitted.end())
    return;
  int window[2];
  dvbridge_measured_window(m_sceneMeasured.get(), layer.width / 2, window);
  if (!dvbridge_measure_submit(m_sceneMeasure.get(), layer.planes[0].texture,
                               layer.planes[1].texture, layer.width, layer.height, window,
                               layer.pts, m_sceneEpoch))
    return;
  m_sceneSubmitted.push_back(layer.pts);
  if (m_sceneSubmitted.size() > 64)
    m_sceneSubmitted.pop_front();
}

void CWinSystemGbmGLESContext::SceneOf(const CDVBridgeGLES::Layer& layer, dvbridge_plain& plain)
{
  if (layer.layout != DVBRIDGE_P010 || !SceneMeasureReady())
    return;
  // a jump of the video (a seek): what was measured around it says nothing of what comes after it,
  // and no scene goes on across it (as DVMeasuredMetadata())
  const double gap = layer.duration > 0 ? 24 * layer.duration : 0;
  if (m_scenePts != DVD_NOPTS_VALUE &&
      (layer.pts < m_scenePts || (gap > 0 && layer.pts > m_scenePts + gap)))
  {
    ++m_sceneEpoch;
    m_sceneSubmitted.clear();
    dvbridge_measure_reset(m_sceneMeasure.get());
    dvbridge_measured_reset(m_sceneMeasured.get(), true);
    dvbridge_scene_map_reset(&m_sceneMap);
  }
  // (the time since the picture before, for a mapping that the user asked to ease within a scene)
  const double since = m_scenePts != DVD_NOPTS_VALUE && layer.pts > m_scenePts ? layer.pts - m_scenePts : 0;
  m_scenePts = layer.pts;
  // (this picture, where it was not measured ahead)
  SceneMeasurePicture(layer);
  dvbridge_measure_collect(
      m_sceneMeasure.get(),
      [](const dvbridge_measured_raw* raw, uint64_t tag, void* context)
      {
        auto* self = static_cast<CWinSystemGbmGLESContext*>(context);
        dvbridge_measured_picture picture;
        if (tag == self->m_sceneEpoch &&
            dvbridge_measured_reduce(self->m_sceneMeasured.get(), raw, &picture))
          dvbridge_measured_add(self->m_sceneMeasured.get(), &picture);
      },
      this);
  dvbridge_measured_l1 l1;
  const bool measured = dvbridge_measured_take(m_sceneMeasured.get(), layer.pts, &l1);
  // (bounded by what the static metadata map from, as libplacebo takes them: the mastering
  // display's white, or MaxCLL without it)
  dvbridge_scene_map_picture now{};
  now.measured = l1.measured;
  now.refresh = l1.refresh;
  now.max_pq = l1.max_pq;
  now.shown_max_pq = l1.shown_max_pq;
  // (the brightest of the scene up to each picture measured after this one, nearest first, for a
  // rise that starts on the pictures before a brighter light; and its average, for the dynamic
  // target where the user asked for it: SceneTrades(), with whether the scene ends among those
  // pictures, as a flash does: such a scene keeps the average of the one before)
  now.ahead_n = std::min<unsigned>(l1.ahead_n, DVBRIDGE_SCENE_MAP_AHEAD_MAX);
  for (unsigned k = 0; k < now.ahead_n; ++k)
    now.ahead_max_pq[k] = l1.ahead_max_pq[k];
  now.avg_pq = l1.avg_pq;
  now.ahead_cut = l1.ahead_cut;
  now.static_peak = plain.max_luma > 0.0f ? plain.max_luma : plain.max_cll;
  // Hades (3.0): and how long it takes to rise and to fall within a scene, where the user asked for it
  m_handMeasured = layer.video;
  FilmBlackSeen(layer.video, layer.pts, l1.own_dark, l1.refresh);
  if (l1.own_burnt && !std::exchange(m_sceneBurntTold, true))
    CLog::Log(LOGINFO, "DVBridge: HDR10 mapped by its own scene: a text burnt into the picture is left out of what is "
                       "measured of it (videoscreen.hadesburntsubs); said once for this video");
  const FilmByHand& film = FilmNow(layer.video);
  now.own_max_pq = l1.own_max_pq;
  m_sceneOwnLight = l1.own_light;
  now.rise = film.speeds.rise;
  now.fall = film.speeds.fall;
  now.seconds = static_cast<float>(since / DVD_TIME_BASE);
  float max = 0.0f;
  plain.scene.present = dvbridge_scene_map_next(&m_sceneMap, &now, &max);
  plain.scene.max_pq = max;
  plain.scene.avg_pq =
      plain.scene.present && m_sceneMap.avg > 0 ? static_cast<float>(m_sceneMap.avg) / 4095.0f : 0.0f;
  // (held at the static peak: mapped by the static metadata themselves, byte for byte)
  plain.scene.at_peak = plain.scene.present && m_sceneMap.at_peak;
  ++m_sceneFrames;
  m_sceneLate += measured ? 0 : 1;
  if (plain.scene.present && !m_sceneTold)
  {
    m_sceneTold = true;
    CLog::Log(
        LOGINFO,
        "DVBridge: HDR10 mapped by its own scene (videoscreen.hadeshdr10scenes): each scene is "
        "measured on the GPU as it plays, and the mapping takes its brightest (level 1 of ST "
        "2094-10, over the area of the picture) instead of the peak of the static metadata of "
        "the video, never above that ({:.0f} cd/m2); within a scene it never falls, and rises "
        "toward a brighter light from the pictures measured before it, whole on the light's own "
        "picture. First scene: brightest {:.0f} cd/m2",
        now.static_peak > 0.0f ? now.static_peak : 10000.0f, PqToNits(max));
  }
  if (m_sceneFrames % 240 == 0)
  {
    CLog::Log(
        LOGINFO,
        "DVBridge: HDR10 mapped by its own scene: {} of the last 240 pictures not measured in "
        "time, {} scenes so far, {} pictures whose brightest rose within a scene, {} more a step "
        "toward a light measured ahead, {} pictures measured above the peak of the static "
        "metadata; mapped now from {:.0f} cd/m2{}",
        m_sceneLate, m_sceneMap.scenes, m_sceneMap.rises, m_sceneMap.ramps, m_sceneMap.bounded,
        PqToNits(max),
        plain.scene.present ? "" : " (nothing measured yet: the static metadata)");
    m_sceneLate = 0;
  }
}

dvbridge_hdr10_mapping CWinSystemGbmGLESContext::DVConversionMappingOf(const VideoPicture& picture,
                                                                      bool sdr,
                                                                      bool plain,
                                                                      bool libplaceboKnee,
                                                                      int sdrContainer,
                                                                      bool saved,
                                                                      bool* profiled) const
{
  dvbridge_hdr10_mapping mapping{};
  mapping.enabled = false;
  const auto settings = SettingsNow();
  // (Hades: as the picture profile of the video gives its settings, or with the settings saved)
  const unsigned int video =
      saved ? KODI::SETTINGS::PROFILES::SETTINGS_SAVED : ProfileVideoOf(picture);
  if (sdr)
  {
    // Hades: to an output that takes no HDR10, always mapped: to its SDR signal, with what the
    // mapping to a display does by default (there are no settings for it: they are for HDR10)
    float xy[8] = {};
    bool known = false;
    if (picture.hasDisplayMetadata && picture.displayMetadata.has_primaries)
    {
      const auto& d = picture.displayMetadata;
      const AVRational q[8] = {d.display_primaries[0][0], d.display_primaries[0][1],
                               d.display_primaries[1][0], d.display_primaries[1][1],
                               d.display_primaries[2][0], d.display_primaries[2][1],
                               d.white_point[0],          d.white_point[1]};
      for (int i = 0; i < 8; ++i)
        xy[i] = q[i].den ? static_cast<float>(av_q2d(q[i])) : 0.0f;
      known = true;
    }
    // (primaries that are no gamut are left out: then the BT.2020 of the signal)
    mapping = KODI::WINDOWING::GBM::BY_HAND::SdrTarget(settings, known ? xy : nullptr);
    // Hades: the curve: the BT.2390 curve with libplacebo's knee where the tone mapping method of the
    // video is that one (VS_TONEMAPMETHOD_BT2390_LIBPLACEBO), as before; else, of Dolby Vision, that
    // of videoscreen.hadesdvsdrcurve (automatic by default: BT.2390 with libplacebo's knee or the
    // report's, or the spline with the shadows of BT.2390, by the display's white and gamma, as
    // measured), or as the picture profile of the video gives it; HDR10, HDR10+ and HLG keep theirs
    // (dvbridge_sdr_curve_of_setting())
    mapping.curve = dvbridge_sdr_curve_of_setting(
        ProfileInt(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVSDRCURVE, video,
                   DVBRIDGE_SDR_CURVE_SETTING_AUTO, profiled),
        &mapping, libplaceboKnee, !plain);
    // Hades: in the container of the SDR output where it is wider than BT.709 (videoscreen.hadessdrhdrgamut, where
    // the display and the driver take it: SdrMappedContainer()): the picture is mapped into it
    // (DVBRIDGE_SDR_CONTAINERS)
    if (sdrContainer == static_cast<int>(KODI::UTILS::SDRWIDE::Container::BT2020))
      mapping.gamut = DVBRIDGE_HDR10_GAMUT_BT2020;
    else if (sdrContainer == static_cast<int>(KODI::UTILS::SDRWIDE::Container::P3_D65))
      mapping.gamut = DVBRIDGE_HDR10_GAMUT_P3_D65;
  }
  else if (settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10MAP) &&
      settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10MAP) != 0 &&
      settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10PEAK) &&
      settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10GAMUT) &&
      settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10CURVE))
  {
    mapping.enabled = true;
    mapping.peak =
        static_cast<float>(settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10PEAK));
    switch (settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10GAMUT))
    {
      case 0: mapping.gamut = DVBRIDGE_HDR10_GAMUT_BT2020; break;
      case 2: mapping.gamut = DVBRIDGE_HDR10_GAMUT_BT709; break;
      default: mapping.gamut = DVBRIDGE_HDR10_GAMUT_P3_D65; break;
    }
    // (Hades: Dolby Vision: the automatic curve, the default, is libplacebo's spline, measured closest to a
    // studio's own grade; that of SMPTE ST 2094-10 Annex B.2 where the user chose it)
    // (or as the picture profile of the video gives it, as the other settings of the picture below)
    mapping.curve = dvbridge_hdr10_curve_of_setting(
        ProfileInt(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10CURVE, video,
                   DVBRIDGE_HDR10_CURVE_SETTING_AUTO, profiled),
        true);
    // Hades: the black of the display (videoscreen.hadesdvhdr10black; 0: the black of the source kept, as
    // before), within what the mapping takes (dvbridge_hdr10_mapping::black)
    mapping.black = Hdr10MappingBlack(settings);
    // Hades: brighter than mastered (videoscreen.hadesdvexpand: 1 the highlights, 2 the mid-tones too), a choice
    // that is not the most faithful; off by default, as mastered
    mapping.expand = std::clamp(ProfileInt(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVEXPAND,
                                           video, DVBRIDGE_EXPAND_OFF, profiled),
                                static_cast<int>(DVBRIDGE_EXPAND_OFF),
                                static_cast<int>(DVBRIDGE_EXPAND_MIDTONES));
    // ... where it starts and how much of its rise it gives (0, 0 at their defaults: the curve as before)
    DVBrighterShape(settings, video, mapping.expand_start, mapping.expand_held);
    // where the colours of the picture can be: the gamut of its mastering display, which the
    // stream's HDR10 metadata gives (red, green, blue in that order, as FFmpeg gives them)
    mapping.source_known = false;
    if (picture.hasDisplayMetadata && picture.displayMetadata.has_primaries)
    {
      const auto& d = picture.displayMetadata;
      const AVRational xy[8] = {d.display_primaries[0][0], d.display_primaries[0][1],
                                d.display_primaries[1][0], d.display_primaries[1][1],
                                d.display_primaries[2][0], d.display_primaries[2][1],
                                d.white_point[0],          d.white_point[1]};
      mapping.source_known = true;
      for (int i = 0; i < 8; ++i)
        mapping.source_xy[i] = xy[i].den ? static_cast<float>(av_q2d(xy[i])) : 0.0f;
      // primaries that are not a gamut are not used: then the BT.2020 of the signal
      if (!dvbridge_hdr10_mapping_valid(&mapping))
        mapping.source_known = false;
    }
    if (!dvbridge_hdr10_mapping_valid(&mapping))
    {
      // (said once: of the mapping that goes out, not of the one of the settings saved)
      if (!saved)
        CLog::Log(LOGWARNING,
                  "DVBridge: the mapping of Dolby Vision as HDR10 to the display is set, but not to "
                  "values that can be used (peak {} cd/m2): the picture is sent as mastered",
                  mapping.peak);
      mapping = dvbridge_hdr10_mapping{};
      mapping.enabled = false;
    }
  }
  // Hades: the trim pass (level 2 or 8) of the metadata where it is for the display's peak
  // (dvbridge_trims.h): where it is asked for (an HDR display: videoscreen.hadesdvtrimpasshdr, on
  // by default; SDR: videoscreen.hadesdvtrimpass, off by default) and the trims are not left out
  // (videoscreen.hadesdvnotrims); where not, why, for the line of the log that says that a block
  // for the peak is not applied
  if (mapping.enabled)
    dvbridge_hdr10_mapping_set_trims(
        &mapping,
        sdr ? ProfileBool(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVTRIMPASS, video,
                          DVBRIDGE_TRIM_PASS_SDR_DEFAULT, profiled)
            : ProfileBool(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVTRIMPASSHDR, video,
                          DVBRIDGE_TRIM_PASS_HDR_DEFAULT, profiled),
        ProfileBool(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVNOTRIMS, video, false, profiled),
        sdr ? DVBRIDGE_TRIM_PASS_SDR_DEFAULT : DVBRIDGE_TRIM_PASS_HDR_DEFAULT);
  // Hades: and, of a plain HDR10 picture, the trades of its mapping that the user asked for
  if (mapping.enabled && plain)
    SceneTrades(mapping,
                saved ? KODI::SETTINGS::PROFILES::SETTINGS_SAVED : DVBRIDGE::VideoNumber(),
                profiled);
  // Hades (3.0): and the shape of its curve and the display's own colours, as the user set them by hand
  KODI::WINDOWING::GBM::BY_HAND::Into(mapping, video, profiled);
  return mapping;
}

dvbridge_hdr10_mapping CWinSystemGbmGLESContext::TakeDVConversionMapping(
    const VideoPicture& picture, bool sdr, bool plain, bool libplaceboKnee, int sdrContainer)
{
  // Hades: and, where the picture profile of the video changed it, the mapping of the settings saved,
  // for the video analyser's comparison (m_dvConvertWithout; nothing of the picture changes)
  const auto kept = std::make_shared<VideoPicture>();
  kept->SetParams(picture);
  m_dvConvertMake =
      [this, kept, sdr, plain, libplaceboKnee, sdrContainer](bool saved, bool* profiled)
  {
    return DVConversionMappingOf(*kept, sdr, plain, libplaceboKnee, sdrContainer, saved, profiled);
  };
  bool profiled = false;
  const dvbridge_hdr10_mapping mapping = m_dvConvertMake(false, &profiled);
  m_dvConvertWithout.profiled = profiled;
  m_dvConvertWithout.mapping = profiled ? m_dvConvertMake(true, nullptr) : dvbridge_hdr10_mapping{};
  // (Hades: told where it changed: dvbridge_hdr10_mapping_same(), every value of it)
  if (!m_dvConvertMappingSet || !dvbridge_hdr10_mapping_same(&mapping, &m_dvConvertMapping) ||
      plain != m_dvConvertMappingPlain)
  {
    if (mapping.enabled && mapping.target == DVBRIDGE_HDR10_TARGET_SDR && plain)
      CLog::Log(
          LOGINFO,
          "DVBridge: an HDR picture (HDR10, HDR10+ or HLG) is mapped to {}: to its SDR signal "
          "({}, {}, its white at {} cd/m2 of the source), with "
          "the {} curve, guided by the stream's HDR10 metadata (an HDR10+ one by its "
          "HDR10+ metadata scene by scene, and by its own tone curve where it carries one "
          "that can be used: the lines of its first picture say); the colours of the source "
          "within {} (the tone mapping method of a reference display)",
          // (Hades: where the output takes HDR, the picture is mapped only because the user
          // chose so: HdrAsSdr())
          m_dvConvertSdr ? "an output that takes no HDR"
          : picture.hdrAsSdrChosen
              ? "SDR on an output that takes HDR, as the user chose for this video (\"As "
                "SDR\")"
              : "SDR on an output that takes HDR, as the user chose "
                "(videoscreen.hadeshdrassdr)",
          KODI::WINDOWING::GBM::BY_HAND::GamutText(mapping), SdrEotfText(mapping), mapping.peak,
          dvbridge_hdr10_curve_name(mapping.curve),
          mapping.source_known ? "the gamut of its mastering display"
                               : "BT.2020 (its mastering display is not known)");
    else if (mapping.enabled && mapping.target == DVBRIDGE_HDR10_TARGET_SDR)
      CLog::Log(LOGINFO,
                "DVBridge: Dolby Vision is rebuilt and mapped to {}: to "
                "its SDR signal ({}, {}, its white at {} cd/m2 of the source), with the "
                "{} curve, guided by each scene's level 1 metadata; the colours of the source "
                "within {}",
                m_dvConvertSdr ? "an output that takes no HDR10"
                : m_dvConvertHdr10Refused
                    ? "SDR on an output that did not take HDR10 for it in this video"
                : picture.hdrAsSdrChosen
                    ? "SDR on an output that takes HDR, as the user chose for this video (\"As "
                      "SDR\")"
                    : "SDR on an output that takes HDR, as chosen for 3D video "
                      "(videoscreen.hades3dcolour)",
                KODI::WINDOWING::GBM::BY_HAND::GamutText(mapping), SdrEotfText(mapping), mapping.peak,
                dvbridge_hdr10_curve_name(mapping.curve),
                mapping.source_known ? "the gamut of its mastering display"
                                     : "BT.2020 (its mastering display is not known)");
    else if (mapping.enabled)
      CLog::Log(LOGINFO,
                "DVBridge: Dolby Vision as HDR10 is mapped to a display of {} cd/m2 and {}, with "
                "the {} curve, guided by each scene's level 1 metadata; the colours of the source "
                "within {}; {}",
                mapping.peak, KODI::WINDOWING::GBM::BY_HAND::GamutText(mapping),
                dvbridge_hdr10_curve_name(mapping.curve),
                mapping.source_known ? "the gamut of its mastering display"
                                     : "BT.2020 (its mastering display is not known)",
                BlackText(mapping.black));
    // (Hades: and the trim pass of the metadata of a picture of Dolby Vision that is mapped; the
    // picture sent as mastered is told only where it is not mapped)
    if (mapping.enabled)
    {
      if (mapping.trims && !plain)
        CLog::Log(LOGINFO,
                  "DVBridge: the trim pass (level 2 or 8) of the metadata is applied to pictures "
                  "mapped to a display of {} cd/m2 where a block of its metadata is for that peak "
                  "(in PQ, as a licensed decoder applies it), as {}; videoscreen.hadesdvnotrims "
                  "turns it off",
                  mapping.peak,
                  sdr ? "videoscreen.hadesdvtrimpass asks (off by default for SDR)"
                      : "videoscreen.hadesdvtrimpasshdr has it (on by default for an HDR display)");
      if (mapping.expand != DVBRIDGE_EXPAND_OFF && !plain)
        CLog::Log(LOGINFO,
                  "DVBridge: brighter than mastered (videoscreen.hadesdvexpand, not the most "
                  "faithful): a scene brighter than {} cd/m2 and dimmer than the display's {} "
                  "cd/m2 is taken up towards that peak, {}{}",
                  mapping.expand_start ? mapping.expand_start : DVBRIDGE_BRIGHTER_START_MIN, mapping.peak,
                  mapping.expand == DVBRIDGE_EXPAND_MIDTONES ? "from 10 cd/m2 (the mid-tones too)"
                                                             : "its highlights",
                  DVBrighterShapeText(mapping.expand_start, mapping.expand_held));
    }
    else if (m_dvConvertMappingSet)
      CLog::Log(LOGINFO, "DVBridge: Dolby Vision as HDR10 is sent as mastered, not mapped");
  }
  if (!m_dvConvertMappingSet || !dvbridge_hdr10_mapping_same(&mapping, &m_dvConvertMapping))
    HandTell("the mapping to the display", mapping);
  m_dvConvertMapping = mapping;
  m_dvConvertMappingSet = true;
  m_dvConvertMappingPlain = plain;
  m_curveFromPlayer = sdr && libplaceboKnee;
  return mapping;
}

dvbridge_hdr10_mapping CWinSystemGbmGLESContext::DVLowLatencyTarget(
    const UTILS::DolbyVideoBlock& dv, bool& manual, bool saved, bool* profiled) const
{
  dvbridge_hdr10_mapping mapping{};
  manual = false;
  if (dv.valid && dv.lowLatency)
  {
    mapping.enabled = true;
    const auto now = SettingsNow();
    // Hades: libplacebo's spline (videoscreen.hadesdvllcurve: 0, the default), measured closest to a studio's own
    // grade; the curve of SMPTE ST 2094-10 Annex B.2 (3), the public description of the display mapping that the
    // metadata is made for; or BT.2390 (1), as before (dvbridge_ll_curve_of_setting())
    // (or as the picture profile of the video of now gives it, as the other settings of the picture
    // below; saved: the settings as they are saved, for the video analyser's comparison)
    const unsigned int video =
        saved ? KODI::SETTINGS::PROFILES::SETTINGS_SAVED : DVBRIDGE::VideoNumber();
    mapping.curve = dvbridge_ll_curve_of_setting(
        ProfileInt(now, CSettings::SETTING_VIDEOSCREEN_HADESDVLLCURVE, video,
                   DVBRIDGE_LL_CURVE_SETTING_DEFAULT, profiled));
    mapping.target = DVBRIDGE_HDR10_TARGET_HDR10;
    // the display of its Low-Latency input: its peak (a 12-bit PQ level in a version 2 block, cd/m2
    // in a version 1 one) and its primaries; the white is D65, which the block does not give
    mapping.peak = static_cast<float>(dv.version == 2 ? UTILS::PqLevelToNits(dv.targetMaxPq)
                                                      : dv.targetMaxNits);
    mapping.gamut = DVBRIDGE_HDR10_GAMUT_CUSTOM;
    // Hades: the trim pass (level 2 or 8) where a block is for this peak, where it is asked for
    // (videoscreen.hadesdvtrimpasshdr, on by default) and the trims are not left out
    // (dvbridge_hdr10_mapping_set_trims())
    dvbridge_hdr10_mapping_set_trims(
        &mapping,
        ProfileBool(now, CSettings::SETTING_VIDEOSCREEN_HADESDVTRIMPASSHDR, video,
                    DVBRIDGE_TRIM_PASS_HDR_DEFAULT, profiled),
        ProfileBool(now, CSettings::SETTING_VIDEOSCREEN_HADESDVNOTRIMS, video, false, profiled),
        DVBRIDGE_TRIM_PASS_HDR_DEFAULT);
    // Hades: brighter than mastered (videoscreen.hadesdvexpand: 1 the highlights, 2 the mid-tones too), a choice
    // that is not the most faithful; off by default, as mastered
    mapping.expand = std::clamp(
        ProfileInt(now, CSettings::SETTING_VIDEOSCREEN_HADESDVEXPAND, video, DVBRIDGE_EXPAND_OFF,
                   profiled),
        static_cast<int>(DVBRIDGE_EXPAND_OFF), static_cast<int>(DVBRIDGE_EXPAND_MIDTONES));
    // ... where it starts and how much of its rise it gives (0, 0 at their defaults: the curve as before)
    DVBrighterShape(now, video, mapping.expand_start, mapping.expand_held);
    const double xy[8] = {dv.redX, dv.redY, dv.greenX, dv.greenY, dv.blueX, dv.blueY, 0.3127, 0.3290};
    for (int i = 0; i < 8; ++i)
      mapping.target_xy[i] = static_cast<float>(xy[i]);
    // Hades: primaries past BT.2020, which the signal cannot carry, made a target that the display can show of what it
    // carries; those of no display left as they are, which the mapping refuses (dvbridge_ll_gamut_of(), and
    // DVLowLatencyTargetUsable() for the log)
    float made[6];
    if (dvbridge_ll_gamut_of(mapping.target_xy, made, nullptr) == DVBRIDGE_LL_GAMUT_EDGE)
      std::copy(std::begin(made), std::end(made), mapping.target_xy);
    // Hades: the peak and the gamut set by hand (videoscreen.hadesdvllmanual), for a display that
    // says more or less than it does (a projector, a display measured)
    const auto settings = SettingsNow();
    if (BoolSetting(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVLLMANUAL, false))
    {
      const int peak = settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVLLPEAK)
                           ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVLLPEAK)
                           : 1000;
      const int gamut = settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVLLGAMUT)
                            ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVLLGAMUT)
                            : 1;
      mapping.peak = static_cast<float>(std::clamp(peak, 40, 4000));
      mapping.gamut = gamut == 0   ? DVBRIDGE_HDR10_GAMUT_BT2020
                      : gamut == 2 ? DVBRIDGE_HDR10_GAMUT_BT709
                                   : DVBRIDGE_HDR10_GAMUT_P3_D65;
      dvbridge_hdr10_gamut_xy(mapping.gamut, mapping.target_xy);
      // ... and its black (videoscreen.hadesdvllblack; 0: the black of the source kept), within what the
      // mapping takes (dvbridge_hdr10_mapping::black)
      const double black = settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVLLBLACK)
                               ? settings->GetNumber(CSettings::SETTING_VIDEOSCREEN_HADESDVLLBLACK)
                               : 0.0;
      mapping.black = std::isfinite(black) ? static_cast<float>(std::clamp(black, 0.0, 0.5)) : 0.0f;
      manual = true;
    }
    // Hades: ... or the black that the block gives for Low-Latency (12-bit PQ in a version 2 block, at
    // most 1.03 cd/m2; cd/m2 in a version 1 one, at most 1), within what the black set by hand takes
    // (0.5 cd/m2), as videoscreen.hadesdvllblackedid asks: the third value of the same target as the
    // peak and the primaries. Hades' EDID corpus: 0 in 40 of 177 version 2 blocks (OLED), a median of
    // 0.035 cd/m2, at most 0.27 (edge-lit LCD TVs of 240 to 370 cd/m2).
    else if (BoolSetting(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVLLBLACKEDID, true))
    {
      const double black =
          dv.version == 2 ? UTILS::PqLevelToNits(dv.targetMinPq) : dv.targetMinNits;
      mapping.black =
          std::isfinite(black) && black > 0.0 ? static_cast<float>(std::min(black, 0.5)) : 0.0f;
    }
    // Hades (3.0): and the shape of its curve and the display's own colours, as the user set them by hand; not of a target
    // that cannot be used, which stays refused (DVLowLatencyTargetUsable())
    if (dvbridge_hdr10_mapping_valid(&mapping))
      KODI::WINDOWING::GBM::BY_HAND::Into(mapping, video, profiled);
  }
  return mapping;
}

bool CWinSystemGbmGLESContext::DVLowLatencyTargetUsable() const
{
  const UTILS::DolbyVideoBlock dv = DVDolbyVideoBlock();
  // (no target of Low-Latency to judge: Low-Latency is not what the display takes)
  if (!dv.valid || !dv.lowLatency)
    return true;
  const std::array<double, 10> key = {static_cast<double>(DVVideoGeneration()),
                                      static_cast<double>(dv.version * 10000 + dv.targetMaxPq),
                                      dv.targetMaxNits,
                                      dv.redX,
                                      dv.redY,
                                      dv.greenX,
                                      dv.greenY,
                                      dv.blueX,
                                      dv.blueY,
                                      static_cast<double>(dv.targetMinPq) + dv.targetMinNits};
  std::unique_lock lock(m_dvLlTargetLock);
  if (m_dvLlTargetKnown && key == m_dvLlTargetKey)
    return m_dvLlTargetUsable;
  bool manual = false;
  const dvbridge_hdr10_mapping mapping = DVLowLatencyTarget(dv, manual);
  m_dvLlTargetUsable = dvbridge_hdr10_mapping_valid(&mapping);
  m_dvLlTargetKnown = true;
  m_dvLlTargetKey = key;
  // Hades: the primaries that the block gives and those that the mapping takes, where they are not the same, and why
  // (dvbridge_ll_gamut_of()), once
  const float given[6] = {static_cast<float>(dv.redX),   static_cast<float>(dv.redY),
                          static_cast<float>(dv.greenX), static_cast<float>(dv.greenY),
                          static_cast<float>(dv.blueX),  static_cast<float>(dv.blueY)};
  float made[6];
  const char* how = nullptr;
  const dvbridge_ll_gamut way = dvbridge_ll_gamut_of(given, made, &how);
  if (!manual && way == DVBRIDGE_LL_GAMUT_EDGE)
    CLog::Log(
        LOGINFO,
        "DVBridge: the display's Dolby Vision block gives Low-Latency primaries past BT.2020, "
        "which the "
        "signal cannot carry ({:.4f},{:.4f} {:.4f},{:.4f} {:.4f},{:.4f}): mapped to {:.4f},{:.4f} "
        "{:.4f},{:.4f} {:.4f},{:.4f}, {} (what measured closest to the display's own gamut within "
        "the "
        "signal: dvbridge_ll_gamut_of())",
        given[0], given[1], given[2], given[3], given[4], given[5], made[0], made[1], made[2],
        made[3], made[4], made[5], how ? how : "");
  else if (!manual && way == DVBRIDGE_LL_GAMUT_REFUSED)
    CLog::Log(LOGWARNING,
              "DVBridge: the display's Dolby Vision block gives Low-Latency primaries that no "
              "display can have "
              "({:.4f},{:.4f} {:.4f},{:.4f} {:.4f},{:.4f}): {}",
              given[0], given[1], given[2], given[3], given[4], given[5], how ? how : "");
  if (!m_dvLlTargetUsable)
    CLog::Log(
        LOGWARNING,
        "DVBridge: the display's Dolby Vision block gives a Low-Latency target that cannot be "
        "used (peak {:.0f} cd/m2, primaries {:.4f},{:.4f} {:.4f},{:.4f} {:.4f},{:.4f}: {}): no "
        "Low-Latency to this display",
        mapping.peak, dv.redX, dv.redY, dv.greenX, dv.greenY, dv.blueX, dv.blueY,
        !(mapping.peak >= DVBRIDGE_HDR10_PEAK_MIN && mapping.peak <= DVBRIDGE_HDR10_PEAK_MAX)
            ? "a peak that the mapping does not take"
        : way == DVBRIDGE_LL_GAMUT_REFUSED
            ? "primaries that no display can have (dvbridge_ll_gamut_of(): the warning before "
              "this says why)"
            : "primaries that make no triangle with the white (D65) inside it");
  return m_dvLlTargetUsable;
}

dvbridge_hdr10_mapping CWinSystemGbmGLESContext::TakeDVLowLatencyMapping(
    const VideoPicture& picture)
{
  const UTILS::DolbyVideoBlock dv = DVDolbyVideoBlock();
  bool manual = false;
  bool profiled = false;
  dvbridge_hdr10_mapping mapping = DVLowLatencyTarget(dv, manual, false, &profiled);
  m_dvLowLatencyManual = manual;
  if (mapping.enabled)
  {
    if (picture.hasDisplayMetadata && picture.displayMetadata.has_primaries)
    {
      const auto& d = picture.displayMetadata;
      const AVRational q[8] = {d.display_primaries[0][0], d.display_primaries[0][1],
                               d.display_primaries[1][0], d.display_primaries[1][1],
                               d.display_primaries[2][0], d.display_primaries[2][1],
                               d.white_point[0],          d.white_point[1]};
      mapping.source_known = true;
      for (int i = 0; i < 8; ++i)
        mapping.source_xy[i] = q[i].den ? static_cast<float>(av_q2d(q[i])) : 0.0f;
      // primaries that are not a gamut are not used: then the BT.2020 of the signal
      if (!dvbridge_hdr10_mapping_valid(&mapping))
      {
        mapping.source_known = false;
        std::fill(std::begin(mapping.source_xy), std::end(mapping.source_xy), 0.0f);
      }
    }
    if (!dvbridge_hdr10_mapping_valid(&mapping))
    {
      CLog::Log(LOGWARNING,
                "DVBridge: the display's Dolby Vision block gives a Low-Latency target that cannot "
                "be used (peak {:.0f} cd/m2, primaries {:.4f},{:.4f} {:.4f},{:.4f} {:.4f},{:.4f}): "
                "no Low-Latency",
                mapping.peak, dv.redX, dv.redY, dv.greenX, dv.greenY, dv.blueX, dv.blueY);
      mapping = dvbridge_hdr10_mapping{};
    }
  }
  // Hades: and, where the picture profile of the video changed it, the target of the settings saved with
  // the same source, for the video analyser's comparison (m_dvLowLatencyWithout; nothing of the picture
  // changes)
  m_dvLowLatencyMake = [this, dv, mapping](bool saved, bool* gave)
  {
    bool ignored = false;
    dvbridge_hdr10_mapping made = DVLowLatencyTarget(dv, ignored, saved, gave);
    made.source_known = mapping.source_known;
    std::copy(std::begin(mapping.source_xy), std::end(mapping.source_xy),
              std::begin(made.source_xy));
    return made.enabled && dvbridge_hdr10_mapping_valid(&made) ? made : dvbridge_hdr10_mapping{};
  };
  m_dvLowLatencyWithout.profiled = profiled && mapping.enabled;
  m_dvLowLatencyWithout.mapping =
      m_dvLowLatencyWithout.profiled ? m_dvLowLatencyMake(true, nullptr) : dvbridge_hdr10_mapping{};
  if (mapping.enabled &&
      (!m_dvLowLatencyMappingSet || !dvbridge_hdr10_mapping_same(&mapping, &m_dvLowLatencyMapping)))
    CLog::Log(
        LOGINFO,
        "DVBridge: Dolby Vision Low-Latency is mapped to the display by LibreELEC Hades (not by "
        "Dolby's display management): to {:.0f} cd/m2 and the primaries {:.4f},{:.4f} "
        "{:.4f},{:.4f} {:.4f},{:.4f} {}, with the {} curve, guided by each scene's level 1 "
        "metadata; the colours of the source within {}; {}{}",
        mapping.peak, mapping.target_xy[0], mapping.target_xy[1], mapping.target_xy[2],
        mapping.target_xy[3], mapping.target_xy[4], mapping.target_xy[5],
        m_dvLowLatencyManual ? "set in the settings (videoscreen.hadesdvllmanual)"
                             : "of its Dolby Vision block",
        dvbridge_hdr10_curve_name(mapping.curve),
        mapping.source_known ? "the gamut of its mastering display"
                             : "BT.2020 (its mastering display is not known)",
        mapping.black > 0.0f && m_dvLowLatencyManual
            ? StringUtils::Format("its black taken to {:.4f} cd/m2, the black of the display set "
                                  "in the settings, with the black level lift of ITU-R BT.2390 "
                                  "(videoscreen.hadesdvllblack)",
                                  mapping.black)
        : mapping.black > 0.0f
            ? StringUtils::Format("its black taken to {:.4f} cd/m2, the black that the display's "
                                  "Dolby Vision block gives for Low-Latency, with the black level "
                                  "lift of ITU-R BT.2390 (videoscreen.hadesdvllblackedid)",
                                  mapping.black)
            : std::string("its black kept"),
        NativeDVLowLatencyOverStandard()
            ? "; the display takes Dolby Vision Standard too, and Low-Latency is sent as the "
              "setting asks (videoscreen.hadesdvllalways)"
            : "");
  if (mapping.enabled && mapping.expand != DVBRIDGE_EXPAND_OFF &&
      (!m_dvLowLatencyMappingSet || !dvbridge_hdr10_mapping_same(&mapping, &m_dvLowLatencyMapping)))
    CLog::Log(LOGINFO,
              "DVBridge: Low-Latency brighter than mastered (videoscreen.hadesdvexpand, not the most "
              "faithful): a scene brighter than {} cd/m2 and dimmer than the display's {:.0f} cd/m2 is "
              "taken up towards that peak, {}{}",
              mapping.expand_start ? mapping.expand_start : DVBRIDGE_BRIGHTER_START_MIN, mapping.peak,
              mapping.expand == DVBRIDGE_EXPAND_MIDTONES ? "from 10 cd/m2 (the mid-tones too)"
                                                         : "its highlights",
              DVBrighterShapeText(mapping.expand_start, mapping.expand_held));
  // Hades: where Low-Latency is sent because the display offers no other form, the user is told, once, how
  // the TV maps the picture itself (DVLowLatencyOnlyUsed() checks the display)
  if (mapping.enabled)
    DVLowLatencyOnlyUsed();
  if (!m_dvLowLatencyMappingSet || !dvbridge_hdr10_mapping_same(&mapping, &m_dvLowLatencyMapping))
    HandTell("the mapping of Low-Latency", mapping);
  m_dvLowLatencyMapping = mapping;
  m_dvLowLatencyMappingSet = true;
  return mapping;
}

void DVBRIDGE::VideoOpened()
{
  if (auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem()))
    window->DVVideoOpened();
}

void DVBRIDGE::DolbyVisionWithoutNativeOutput(const CDVDStreamInfo& stream)
{
  // Hades: what in the stream itself keeps the bridge from it, once a video; and then the user is
  // not told to change the display, which would not bring Dolby Vision to this video
  const StreamKeptOut kept = StreamKeptOutOf(
      stream.dovi.dv_profile != 0, (stream.codecOptions & CODEC_FORCE_SOFTWARE) != 0,
      stream.interlaced, !stream.stereo_mode.empty(),
      SourceFitsRaster(stream.width, stream.height));
  if (kept != StreamKeptOut::NONE)
  {
    CLog::Log(LOGINFO, "DVBridge: {}",
              StreamKeptOutReason(kept, stream.width, stream.height, stream.stereo_mode));
    return;
  }
  if (auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem()))
    window->DVStreamWithoutNativeOutput();
}

bool CWinSystemGbmGLESContext::DVBridgeRequested(const VideoPicture* picture)
{
  return DVBRIDGE::WantsNativeOutput(picture);
}

int CWinSystemGbmGLESContext::VideoOutputBitDepth(const VideoPicture* picture) const
{
  // A picture that the renderer does not draw natively (system-memory frames, zoom, a mode that
  // cannot carry the transport) keeps the ordinary output depth.
  // (Hades: nor an SDR picture that the menus in Dolby Vision carry, asked by its renderer: SdrInDVMenus())
  return (m_dvRendererNative && DVBridgeRequested(picture)) ||
                 (picture && m_dvMenusSdrAsked && SdrInDVMenus(*picture))
             ? 8
             : CWinSystemGbmEGLContext::VideoOutputBitDepth(picture);
}

bool CWinSystemGbmGLESContext::DVBridgeBeginRejected(const char* stage, const std::string& detail)
{
  const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  if (m_dvBeginFailures.Record(now))
    CLog::Log(LOGERROR,
              "DVBridge: native output not started stage={} failures={} output={}x{} "
              "bit_depth={} gles3={}{}",
              stage, m_dvBeginFailures.Count(), m_nWidth, m_nHeight, GetOutputBitDepth(),
              m_renderableType == EGL_OPENGL_ES3_BIT, detail.empty() ? "" : ": " + detail);
  return false;
}

bool CWinSystemGbmGLESContext::HeldSignalIsNow() const
{
  if (!m_outputHandover.HoldsOutput() || m_outputHandover.HeldHdr10Tunnel())
    return true;
  const DV_DISPLAY::Signal now = NativeDVSignal();
  return m_outputHandover.HeldLowLatency() == (now == DV_DISPLAY::Signal::LOW_LATENCY) &&
         m_outputHandover.HeldHdmi14b() == (now == DV_DISPLAY::Signal::HDMI14B);
}

bool CWinSystemGbmGLESContext::BeginDVBridge(bool hdr10Tunnel, int guiTransfer)
{
  m_dvBeginCode = "";
  // Hades: the output captured is of the other kind than this video's: put back first
  if (m_outputHandover.HoldsOutput() && m_outputHandover.HeldHdr10Tunnel() != hdr10Tunnel &&
      !EndDVBridge())
    return DVBridgeBeginRejected("the-output-of-the-other-kind-could-not-be-put-back");
  if (hdr10Tunnel ? Hdr10TunnelDisabled() : NativeDVOutputDisabled())
    return DVBridgeBeginRejected("disabled-after-a-failure");
  // Hades: the size that native output goes out in: 3840x2160, or 1920x1080 in a window of that size
  // where the user turned it on (DVRasters()); never HDR over the tunnel, nor from one to the other
  // with the output held
  const DVBRIDGE::RasterSize raster =
      hdr10Tunnel ? DVBRIDGE::RasterSize()
                  : DVBRIDGE::RasterOfWindow(m_nWidth, m_nHeight, DVRasters());
  if (m_nWidth != raster.width || m_nHeight != raster.height || GetOutputBitDepth() != 8 ||
      m_renderableType != EGL_OPENGL_ES3_BIT)
    return DVBridgeBeginRejected("output-mode-depth-or-gles3");
  if (m_outputHandover.HoldsOutput())
  {
    if (raster.width != m_dvRaster.width)
      return DVBridgeBeginRejected("another-size-than-the-output-was-taken-in");
    if (!m_dvBridge || !m_guiCompositing || !m_compositeShader)
      return DVBridgeBeginRejected("gui-compositing");
    // Hades: a picture profile chosen by hand for the video of now: what this output read of it
    // when it started is read again, with this frame
    if (m_dvProfileChanged.exchange(false))
      DVProfileReread();
    ProfileMappingsReread();
    // Hades: Low-Latency that goes on from the video before or from the menus, or whose picture profile
    // changed just now
    // (CDVModeMove::HandsOver()): this video's pictures are mapped by its own mapping
    // (TakeDVLowLatencyMapping(): the gamut of its mastering display, and the settings of
    // Low-Latency read when it started), not by that of what had the output before it; given to
    // the bridge once, where it is another one. Fail closed: without one, or with one that the
    // bridge does not take, its frames are not shown, and native output ends after them.
    // (3.0: and with the black of the film, once it is learned: WithFilmBlack())
    const bool heldLowLatency = !hdr10Tunnel && m_outputHandover.HeldLowLatency();
    const dvbridge_hdr10_mapping lowLatencyMapping =
        heldLowLatency ? WithFilmBlack(m_dvLowLatencyMapping, DVBRIDGE::VideoNumber()) : dvbridge_hdr10_mapping{};
    if (heldLowLatency && !m_dvBridge->LowLatencyMappingIs(lowLatencyMapping))
    {
      if (!lowLatencyMapping.enabled)
        return DVBridgeBeginRejected("low-latency-mapping");
      if (!m_dvBridge->SetLowLatency(&lowLatencyMapping))
        return DVBridgeBeginRejected("low-latency-renderer");
      CLog::Log(LOGINFO, "DVBridge: Dolby Vision Low-Latency goes on with the mapping of this "
                         "video as it is now (the lines above)");
    }
    return true;
  }
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return DVBridgeBeginRejected("atomic-drm");
  if (!m_dvBridge)
    m_dvBridge = std::make_unique<CDVBridgeGLES>();
  if (!m_dvBridge->Initialize())
    return DVBridgeBeginRejected("bridge-initialize");
  if (!m_dvBridge->SetRaster(raster.width, raster.height))
    return DVBridgeBeginRejected("raster");
  m_dvRaster = raster;
  // (a bridge kept from an earlier native output: the window surface may be another one)
  m_dvBridge->UpdateScanout();
  // Hades: Dolby Vision Low-Latency, where the display offers no other and it is turned on: the
  // pictures mapped to the display (TakeDVLowLatencyMapping()), packed without metadata, and the
  // InfoFrames of Low-Latency. Fail closed: without a mapping that can be used, no native output.
  // (Hades: not for HDR over the tunnel, which is none of the Dolby Vision signals)
  const bool lowLatency = !hdr10Tunnel && NativeDVLowLatency();
  if (lowLatency && !m_dvLowLatencyMapping.enabled)
    return DVBridgeBeginRejected("low-latency-mapping");
  if (!m_dvBridge->SetLowLatency(lowLatency ? &m_dvLowLatencyMapping : nullptr))
    return DVBridgeBeginRejected("low-latency-renderer");
  // Hades: HDR over the tunnel: its pictures are drawn as they are (CDVBridgeGLES::SetTunnel())
  if (!m_dvBridge->SetTunnel(hdr10Tunnel))
    return DVBridgeBeginRejected("hdr10-tunnel-renderer");
  // Hades: ... or the HDMI 1.4b signalling, where the display asks for it and it is turned on
  // (fail closed where the driver cannot send it: the capture says so)
  const bool hdmi14b = !hdr10Tunnel && NativeDVHdmi14b();
  // Hades: BT.2020 in the AVI InfoFrame of the Standard tunnel, where it is set
  // (videoscreen.hadesdvavibt2020), as the output is taken
  {
    const auto component = CServiceBroker::GetSettingsComponent();
    m_outputHandover.SetAviBt2020(BoolSetting(component ? component->GetSettings() : nullptr,
                                              CSettings::SETTING_VIDEOSCREEN_HADESDVAVIBT2020,
                                              false));
  }
  // Hades: ... and a display whose Dolby Vision block is not known, which its user tries or saw
  m_outputHandover.SetDisplayTried(DVDolbyVideoBlock().tried);
  // Hades: ... and the content type of the AVI InfoFrame (ContentType.h): "No Data" for Dolby
  // Vision that the TV processes (ITC 0, as licensed players send it), Cinema for Low-Latency
  if (!m_outputHandover.HoldsOutput())
  {
    const char* const contentType = ContentTypeForTransport(lowLatency, hdr10Tunnel);
    m_outputHandover.SetContentType(contentType);
    if (contentType)
      CLog::Log(LOGINFO,
                "DVBridge: the AVI InfoFrame of the tunnel says the content type \"{}\" "
                "(\"Content type\", System > Display)",
                contentType);
  }
  if (!m_outputHandover.HoldsOutput() &&
      !m_outputHandover.TakeOver(*drm, EndedStereoInfoFrame(), lowLatency, hdmi14b, hdr10Tunnel))
  {
    // Hades: what the output lacks, in the log, and a reason of its own on the Dolby Vision page of
    // the player information (DVBeginRejectedCode())
    m_dvBeginCode = "capture";
    return DVBridgeBeginRejected("output-state-capture", m_outputHandover.TakeOverFailure());
  }
  // Hades: the end of the HDR signalling of the video before still waits (CModeChangeHold, STOP):
  // what the capture kept to put back is what the screen has, not what Kodi has asked for since,
  // which goes back after it when native output ends. The transport frames carry what the end
  // waited for.
  if (m_modeHold.Holding() == CModeChangeHold::Kind::STOP)
  {
    m_dvRestoreRequeue = true;
    if (m_modeHold.Cancel())
      TellModeHoldEnd();
  }
  m_compositeShader.reset();
  // (Hades: HDR over the tunnel composites the GUI for the transfer of the picture, as it is: PQ or
  // HLG)
  if (!SetGuiCompositing(hdr10Tunnel && guiTransfer ? guiTransfer : AVCOL_TRC_SMPTE2084))
  {
    // Hades: the capture that this call made, before anything of native output was committed, is
    // given back (as DVMenusBegin() does): left captured, the output would be taken for one that
    // native output has while it is the ordinary one, and every frame after it would be refused
    // for "gui-compositing". Given back by the restoration that carries what Kodi has asked for
    // since (m_dvRestoreRequeue); where the display refuses it, it is tried again once a second.
    const bool rejected = DVBridgeBeginRejected("gui-compositing-setup");
    if (m_outputHandover.HoldsOutput() && !m_outputHandover.TransportOn() && !EndDVBridge())
      m_dvRestoreRetry = std::chrono::steady_clock::now();
    return rejected;
  }
  if (m_dvBeginFailures.Count())
    m_dvBeginFailures.Reset();
  DVNativeOutputBegins();
  return true;
}

bool CWinSystemGbmGLESContext::Hdr10TunnelOwnsOutput() const
{
  return m_outputHandover.HeldHdr10Tunnel();
}

// Hades: what the ordinary output sends of HDR10 in a mode, asked once for each mode with a
// TEST_ONLY commit of
// what a video of HDR10 would set (as ProbeHdr10DepthAhead() does for its depth): the answer of the
// driver
// (DVBRIDGE_LINK_FORMAT) as the link that HDR10Tunnel.h knows, or "not known" (a "no": fail closed)
namespace
{
// Hades: a mode, for what is remembered of the tunnel in it
uint64_t Hdr10TunnelModeKey(const drmModeModeInfo& mode)
{
  return (static_cast<uint64_t>(mode.hdisplay) << 48) ^
         (static_cast<uint64_t>(mode.vdisplay) << 36) ^ (static_cast<uint64_t>(mode.clock) << 12) ^
         mode.htotal ^ (static_cast<uint64_t>(mode.vtotal) << 24) ^ 1;
}
} // namespace

// Hades: what the frames of the tunnel cost (CHdr10TunnelGuard): where they do not keep up with the
// refresh, the
// mode is given up for the tunnel for the rest of the session, with the numbers in the log; the
// renderer then
// goes back to the ordinary output (Hdr10TunnelWanted() says no: DVBridgeConfigChanged())
void CWinSystemGbmGLESContext::Hdr10TunnelGuardFrame(double gpuMs, bool missed)
{
  const double period = DVRefreshPeriodMs();
  const bool trip =
      missed ? m_hdr10TunnelGuard.Missed(period) : m_hdr10TunnelGuard.Frame(gpuMs, period);
  // Hades: a higher clock of the GPU first, where it may help
  if (m_gpuPower && !m_hdr10TunnelSlowTold)
  {
    const bool holds = m_hdr10TunnelGuard.Hold(m_gpuPower->MayHelp());
    if (holds || m_hdr10TunnelGuard.Ended())
    {
      const auto& w = m_hdr10TunnelGuard.Last();
      ClockFirst(GPUPOWER::PaceReport::From::TUNNEL, holds, holds,
                 static_cast<double>(w.late) / KODI::WINDOWING::GBM::HDR10_TUNNEL::CHdr10TunnelGuard::WINDOW,
                 w.avgMs);
    }
    if (holds)
      return;
  }
  if (!trip || m_hdr10TunnelSlowTold)
    return;
  m_hdr10TunnelSlowTold = true;
  const drmModeModeInfo* mode = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
  if (mode)
  {
    std::unique_lock lock(m_hdr10TunnelLock);
    m_hdr10TunnelSlow.insert(Hdr10TunnelModeKey(*mode));
  }
  const auto& n = m_hdr10TunnelGuard.Last();
  CLog::Log(LOGWARNING,
            "DVBridge: HDR over the tunnel does not keep up with this display in {}x{} @ {:.3f} "
            "Hz: in the last "
            "{} frames the GPU took {:.1f} ms on average and {:.1f} ms at most for a refresh of "
            "{:.1f} ms, and {} "
            "of them took more than {:.0f} % of it (or were not shown); the video goes back to the "
            "ordinary "
            "output, and the tunnel is not tried again in this mode in this session",
            mode ? mode->hdisplay : 0, mode ? mode->vdisplay : 0,
            mode && mode->htotal && mode->vtotal
                ? mode->clock * 1000.0 / (static_cast<double>(mode->htotal) * mode->vtotal)
                : 0.0,
            KODI::WINDOWING::GBM::HDR10_TUNNEL::CHdr10TunnelGuard::WINDOW, n.avgMs, n.maxMs,
            n.periodMs, n.late,
            100.0 * KODI::WINDOWING::GBM::HDR10_TUNNEL::CHdr10TunnelGuard::BUDGET);
}

int CWinSystemGbmGLESContext::Hdr10TunnelOrdinaryLink(const drmModeModeInfo& mode)
{
  namespace T = KODI::WINDOWING::GBM::HDR10_TUNNEL;
  // (Hades: with the depth that HDR goes out at, as the menus may hold the link at 8 bits (Intel over
  // HDMI): the driver said RGB at 8 bits for a mode that carries HDR in 10 or 12)
  const auto maxBpc = HdrMaxBpc();
  const auto key = std::pair(HdrDepthKey(mode.clock, mode.hdisplay, mode.vdisplay, mode.htotal,
                                         mode.vtotal, mode.flags),
                             maxBpc);
  std::unique_lock lock(m_hdr10TunnelLock);
  if (m_hdr10TunnelLinkKey == key)
    return m_hdr10TunnelLink;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm ? drm->GetConnector() : nullptr;
  const char* const guard = "DVBRIDGE_HDR10_DEEP_COLOR";
  // (the mode must be the one on the output, and the output must not be one that native output has
  // captured: the answer is that of the ordinary configuration. Not asked then: the verdict stays
  // "not
  // known" and is asked again with the next picture.)
  if (!connector || !drm->SelectedModeOnOutput() || m_outputHandover.HoldsOutput() ||
      !connector->SupportsProperty(guard) ||
      !connector->SupportsProperty(DVBRIDGE::LINK::PROPERTY) ||
      !connector->SupportsProperty("HDR_OUTPUT_METADATA") ||
      !connector->SupportsProperty("Colorspace"))
    return static_cast<int>(T::Link::UNKNOWN);
  hdr_output_metadata metadata{};
  metadata.metadata_type = KODI::UTILS::HDMI_STATIC_METADATA_TYPE1;
  metadata.hdmi_metadata_type1.eotf = static_cast<uint8_t>(KODI::UTILS::Eotf::PQ);
  metadata.hdmi_metadata_type1.metadata_type = KODI::UTILS::HDMI_STATIC_METADATA_TYPE1;
  const uint16_t primaries[3][2] = {{35400, 14600}, {8500, 39850}, {6550, 2300}};
  for (int i = 0; i < 3; i++)
  {
    metadata.hdmi_metadata_type1.display_primaries[i].x = primaries[i][0];
    metadata.hdmi_metadata_type1.display_primaries[i].y = primaries[i][1];
  }
  metadata.hdmi_metadata_type1.white_point.x = 15635;
  metadata.hdmi_metadata_type1.white_point.y = 16450;
  metadata.hdmi_metadata_type1.max_display_mastering_luminance = 1000;
  metadata.hdmi_metadata_type1.min_display_mastering_luminance = 50;
  metadata.hdmi_metadata_type1.max_cll = 1000;
  metadata.hdmi_metadata_type1.max_fall = 400;
  CDRMPropertyBlob blob(drm->GetFileDescriptor(), &metadata, sizeof(metadata));
  const auto colorspace = connector->GetPropertyEnumValue("Colorspace", "BT2020_RGB");
  std::string where = StringUtils::Format("{}x{} @ {:.3f} Hz", mode.hdisplay, mode.vdisplay,
                                          mode.htotal && mode.vtotal
                                              ? mode.clock * 1000.0 /
                                                    (static_cast<double>(mode.htotal) * mode.vtotal)
                                              : 0.0);
  int answer = static_cast<int>(T::Link::UNKNOWN);
  if (blob.IsValid() && colorspace)
  {
    std::vector<std::pair<const char*, uint64_t>> properties{
        {"HDR_OUTPUT_METADATA", blob.Get()}, {"Colorspace", *colorspace}, {guard, 1}};
    if (maxBpc)
      properties.emplace_back("max bpc", *maxBpc);
    // (the rule of the driver for HDR in YCbCr 4:2:0: "deep", its default, the way HDR10 goes out
    // unless the user chose otherwise, which Hdr10TunnelWanted() steps aside for)
    if (connector->SupportsProperty(DVBRIDGE::LINK::HDR_YCBCR420))
      if (const auto value = connector->GetPropertyEnumValue(DVBRIDGE::LINK::HDR_YCBCR420, "deep"))
        properties.emplace_back(DVBRIDGE::LINK::HDR_YCBCR420, *value);
    const auto test = drm->TestConnectorProperties(properties);
    DVBRIDGE::LINK::Format link;
    if (test != CDRMAtomic::PropertyTest::UNSUPPORTED)
      if (const auto value = connector->ReadPropertyValue(DVBRIDGE::LINK::PROPERTY);
          value && *value)
        link = DVBRIDGE::LINK::Parse(
            connector->GetPropertyBitmaskNames(DVBRIDGE::LINK::PROPERTY, *value));
    const auto refused =
        test == CDRMAtomic::PropertyTest::REFUSED ? drm->ReadRefused() : std::vector<std::string>{};
    const bool shallow = DVBRIDGE::REFUSED::Has(refused, DVBRIDGE::REFUSED::HDR10_DEPTH);
    if (link.Known() && (test == CDRMAtomic::PropertyTest::ACCEPTED || shallow))
      answer = static_cast<int>(T::LinkOf(link.format, link.bpc));
    CLog::Log(
        LOGINFO,
        "HDR over the tunnel: HDR10 in {} would go out as {}{}, as the driver answers a TEST_ONLY "
        "commit of it",
        where,
        link.Known()
            ? DVBRIDGE::LINK::DisplayName(link.format) + " at " + std::to_string(link.bpc) + " bits"
            : std::string("a format that the driver does not say"),
        answer == static_cast<int>(T::Link::UNKNOWN) ? " (not known to the rule: no tunnel)" : "");
  }
  m_hdr10TunnelLinkKey = key;
  m_hdr10TunnelLink = answer;
  return answer;
}

bool CWinSystemGbmGLESContext::Hdr10TunnelWanted(const VideoPicture& picture)
{
  namespace T = KODI::WINDOWING::GBM::HDR10_TUNNEL;
  // (asked for every picture that configures: an SDR picture, and one of Dolby Vision, which goes
  // its own
  // ways, are no business of this, and cost nothing here)
  if ((picture.color_transfer != AVCOL_TRC_SMPTE2084 &&
       picture.color_transfer != AVCOL_TRC_ARIB_STD_B67) ||
      picture.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
    return false;
  // (Hades: nor one that goes out as SDR by the user's choice, HdrAsSdr(): it has no HDR to carry)
  if (HdrAsSdr(picture))
    return false;
  const auto settings = SettingsNow();
  T::Input in;
  in.setting = BoolSetting(settings, CSettings::SETTING_VIDEOSCREEN_HADESHDR10TUNNEL, true);
  // Hades (2.0): ... and in every mode, where the ordinary output is RGB at 10 bits or more too
  // (HDR10Tunnel.h, Input::everyMode): off without the setting
  in.everyMode = BoolSetting(settings, CSettings::SETTING_VIDEOSCREEN_HADESHDR10TUNNELALL, false);
  in.disabled = Hdr10TunnelDisabled();
  // (the modes where the frames of the tunnel did not keep up: not again in this session)
  if (m_DRM && m_DRM->GetSelectedMode())
  {
    std::unique_lock lock(m_hdr10TunnelLock);
    in.tooSlow = m_hdr10TunnelSlow.count(Hdr10TunnelModeKey(*m_DRM->GetSelectedMode())) != 0;
  }
  // (a choice of the user's for this output is theirs: the colour format, RGB at 8 bits for HDR,
  // the HDR10
  // picture adapted to the display; the tunnel carries the picture as it is)
  in.formatChosen =
      (settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESCOLORFORMAT) &&
       settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESCOLORFORMAT) != 0) ||
      (settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESHDR420) &&
       settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESHDR420) == 1) ||
      (picture.hdrType != StreamHdrType::HDR_TYPE_DOLBYVISION && Hdr10AdaptWanted(picture));
  in.eightBitsChosen = settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESMAXBPC) &&
                       settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESMAXBPC) == 8;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm ? drm->GetConnector() : nullptr;
  const drmModeModeInfo* mode = drm ? drm->GetSelectedMode() : nullptr;
  if (connector)
  {
    in.kernelBackend = COutputHandover::DriverOf(*connector) == COutputHandover::Driver::KMS_PROPERTIES;
    in.hasProperty = COutputHandover::SupportsHdr10Tunnel(*connector);
    in.hdmiTmds = connector->GetType().rfind("HDMI", 0) == 0;
    // Hades: ... and not where the check of the output found that this card changes its pixels
    if (in.kernelBackend && in.hasProperty)
      in.checkNotExact = OutputCheckNotExact(*connector);
  }
  const bool pq = picture.color_transfer == AVCOL_TRC_SMPTE2084;
  const bool hlg = picture.color_transfer == AVCOL_TRC_ARIB_STD_B67;
  DisplayTunnelFacts(hlg, in.displayYcbcr422, in.displayHdr);
  const bool dolbyVision = picture.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION;
  in.hdrPicture = T::IsHdrPicture(pq, hlg, dolbyVision);
  in.pictureTaken =
      T::PictureTaken(pq, hlg, picture.color_primaries == AVCOL_PRI_BT2020,
                      picture.color_space == AVCOL_SPC_BT2020_NCL,
                      (picture.iFlags & DVP_FLAG_INTERLACED) != 0, !picture.stereoMode.empty());
  // Hades: and never while the window is split between the eyes, as a 3D picture
  // (KODI::UTILS::STEREO3D::NativeOutputTakes())
  if (!KODI::UTILS::STEREO3D::NativeOutputTakes(GetGfxContext().GetStereoMode()))
    in.pictureTaken = false;
  in.nativeDolbyVision = PictureEligible(&picture, false);
  if (mode)
  {
    in.width = mode->hdisplay;
    in.height = mode->vdisplay;
    in.refresh = mode->htotal && mode->vtotal
                     ? mode->clock * 1000.0 / (static_cast<double>(mode->htotal) * mode->vtotal)
                     : 0.0;
  }
  // (what the ordinary output sends is asked only where every other condition holds: a TEST_ONLY
  // commit
  // for a video that cannot go over the tunnel anyway is no use)
  T::Input without = in;
  without.ordinary = T::Link::RGB8;
  T::Why why = T::Decide(without);
  if (why == T::Why::USE && mode)
  {
    in.ordinary = static_cast<T::Link>(Hdr10TunnelOrdinaryLink(*mode));
    why = T::Decide(in);
  }
  // Hades: told when it changes (the picture is asked about often: for every frame that configures)
  const uint64_t key = mode ? (static_cast<uint64_t>(mode->hdisplay) << 40) ^
                                  (static_cast<uint64_t>(mode->vdisplay) << 20) ^ mode->clock
                            : 0;
  {
    std::unique_lock lock(m_hdr10TunnelLock);
    if (m_hdr10TunnelToldWhy != static_cast<int>(why) || m_hdr10TunnelToldKey != key)
    {
      m_hdr10TunnelToldWhy = static_cast<int>(why);
      m_hdr10TunnelToldKey = key;
      if (why == T::Why::USE)
        CLog::Log(
            LOGINFO,
            "HDR over the tunnel: used for this {} video in {}x{} @ {:.3f} Hz: the display takes "
            "YCbCr 4:2:2, and the ordinary output would send {}",
            hlg ? "HLG" : "HDR10", in.width, in.height, in.refresh,
            in.ordinary == T::Link::RGB8 ? "RGB at 8 bits"
            : in.ordinary == T::Link::YCBCR420
                ? "YCbCr 4:2:0"
                : "RGB at 10 bits or more (HDR at 12 bits in every mode)");
      else if (why == T::Why::CHECK)
        CLog::Log(
            LOGINFO,
            "HDR over the tunnel: not used for this video (check): the last \"Check the Dolby "
            "Vision output\" found that this graphics card changes the pixels of the tunnel on "
            "{}; the ordinary output as before. A new check after a change of the system "
            "says how it does then",
            connector ? connector->GetName() : std::string("this output"));
      else if (why != T::Why::SETTING)
        CLog::Log(
            LOGINFO,
            "HDR over the tunnel: not used for this video ({}): the ordinary output as before",
            T::Code(why));
    }
  }
  return why == T::Why::USE;
}

void CWinSystemGbmGLESContext::SetHDRFrame(const KODI::WINDOWING::HDRFrame& frame)
{
  if (m_outputHandover.HeldHdr10Tunnel())
  {
    m_tunnelPacket = frame.plus;
    m_tunnelLight = frame.light;
    return;
  }
  CWinSystemGbm::SetHDRFrame(frame);
}

void CWinSystemGbmGLESContext::SetHDR10Plus(const std::optional<std::array<uint8_t, 27>>& payload)
{
  // A prepared tunnel picture may still fail to take the GUI, pack or swap. Until it has
  // succeeded, do not leave its packet in the request for the next frame or restoration.
  if (m_outputHandover.HeldHdr10Tunnel())
  {
    m_tunnelLight.reset();
    m_tunnelPacket = payload;
    return;
  }
  CWinSystemGbm::SetHDR10Plus(payload);
}

bool CWinSystemGbmGLESContext::FrameCaptured()
{
  // A request is taken up for one frame at a time, the one that is drawn now.
  using KODI::RENDERING::CAPTURE::CaptureContent;
  const auto captures = CServiceBroker::GetCaptureService();
  return captures && (!captures->TakeActive(CaptureContent::COMPOSITE).empty() ||
                      !captures->TakeActive(CaptureContent::VIDEO).empty());
}

bool CWinSystemGbmGLESContext::PictureAlone(bool captured) const
{
  // Hades: a frame whose GUI pass was left out has the GUI of the frame before (m_guiFboClean says
  // if it was empty: it is set where the frame was composited, from the count of its elements)
  const bool guiEmpty =
      m_guiWillRender ? GetGUIElementCount() == 0 : (m_guiReusing && m_guiFboClean);
  return (m_guiWillRender || m_guiReusing) && guiEmpty && !m_dvOverlays && !captured;
}

int CWinSystemGbmGLESContext::RenderHdr10Tunnel(const CDVBridgeGLES::Layer& layer,
                                                const dvbridge_plain& plain,
                                                const CRect& source,
                                                const CRect& dest,
                                                unsigned int serial)
{
  m_dvFrame = false;
  m_tunnelPacket.reset();
  m_tunnelLight.reset();
  m_tunnelSerial = serial;
  m_dvRepeat = false;
  m_dvPrepared = {}; // (a picture of the tunnel is never kept on the screen in place of a new one)
  m_dvFramePts = layer.pts;
  m_dvStepFrame = {};
  m_dvGpuTimerFrame = -1;
  m_dvDrawnOver = false;
  // (Hades: not while the output is left for the link, as native Dolby Vision: CNativeRelink)
  if (m_dvNativeRelink.Holds(SteadyNowNs() / 1000000, m_dispReset) ||
      !BeginDVBridge(true, m_compositeTransfer))
  {
    m_dvShown = {};
    return -1;
  }
  const DVBRIDGE::ConversionPlace place =
      DVBRIDGE::PlaceConversion(source.x1, source.y1, source.x2, source.y2, dest.x1, dest.y1,
                                dest.x2, dest.y2, layer.width, layer.height, m_nWidth, m_nHeight);
  if (!place.valid)
    return -1;
  dvbridge_view view{};
  view.src_x0 = place.srcX0;
  view.src_y0 = place.srcY0;
  view.src_x1 = place.srcX1;
  view.src_y1 = place.srcY1;
  view.dst_x = place.dstX;
  view.dst_y = place.dstY;
  view.dst_width = place.dstWidth;
  view.dst_height = place.dstHeight;
  // Hades: the planes of this picture (HDR10 sent as Dolby Vision), measured by the video analyser while it is
  // open (its input: HadesScopesInput.h), before its passes are timed; nothing of them changes
  if (HADES_SCOPES::IsActive() && layer.stereo == 0 &&
      m_stereoRole == KODI::UTILS::STEREO3D::Role::NONE)
    HADES_SCOPES::TapInput(layer, plain, place.srcX0, place.srcY0, place.srcX1, place.srcY1);
  // Hades: the GPU time of the frame (the timer of native output; the guard reads it,
  // DVGpuTimerCollect())
  DVGpuTimerCollect();
  DVGpuTimerMark(true);
  if (!m_hdr10TunnelNoTimerTold && m_dvGpuTimerChecked && !m_dvGpuTimers[0].begin)
  {
    m_hdr10TunnelNoTimerTold = true;
    CLog::Log(LOGINFO,
              "DVBridge: the frames of HDR over the tunnel cannot be timed here (no "
              "GL_EXT_disjoint_timer_query): the tunnel is kept while its frames are shown, and "
              "turned off only if they are not");
  }
  // Hades: the 3D LUT of the display: none for HDR that the display maps itself (DisplayLut.h)
  if (m_dvBridge)
    m_dvBridge->SetLuts(LutFor(DISPLAY_LUT::Output::HDR_DISPLAY_MAPS));
  // Hades (3.0): packed as it is drawn, the same bytes in a pass less, where nothing is over the picture
  // (CHdr10TunnelAtOnce)
  const bool alone = PictureAlone(FrameCaptured());
  const bool atOnce = m_hdr10TunnelAtOnce.Takes(serial, alone, m_hdr10TunnelGuard.KeepsUp());
  m_dvFrame = m_dvBridge && m_dvBridge->PrepareTunnel(layer, plain, view, serial, atOnce);
  LutDrawn(m_dvFrame, false, false);
  // Hades: a picture drawn again that took what its frame before made (CDVBridgeGLES::Reused())
  // costs less than a picture: the guard of the tunnel does not take its time
  const bool reused = m_dvFrame && m_dvBridge->Reused();
  DVFilmFrame(!reused, alone);
  DVGpuTimerTag(false, false, false, false, false, 0, !reused, false, 0, false, 0, false, false, false);
  if (!m_dvFrame)
  {
    m_dvShown = {};
    return -1;
  }
  if (m_gpuPower)
    m_gpuPower->Drawn(GPUPOWER::Drawing::NATIVE);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  return 1;
}

void CWinSystemGbmGLESContext::DVRelinkTried(bool restored)
{
  m_dvNativeRelink.Tried(restored, SteadyNowNs() / 1000000);
  if (restored)
    return;
  // (asked again once a second, as any restoration that the driver refuses: PresentRender())
  m_dvRestoreRetry = std::chrono::steady_clock::now();
  CLog::Log(LOGWARNING, "Hot-plug: the driver refused the end of native Dolby Vision for the link: "
                        "it is asked for again once a second, and no frame goes out until then");
}

void CWinSystemGbmGLESContext::DVNativeOutputBegins()
{
  m_dvNativeRelink.Ended();
  // Hades: nothing of this output is on the screen yet; the settings of the engine (whether a
  // picture that is there is kept instead of being drawn again among them) are read for each
  // native output
  m_dvShown = {};
  m_dvRepeatFlipPending = false;
  m_hdr10TunnelGuard.Reset();
  m_hdr10TunnelAtOnce = {};
  m_hdr10TunnelSlowTold = false;
  // (a picture profile chosen by hand for the video before now is in what is read here)
  m_dvProfileChanged = false;
  DVEngineRead();
  // Hades: what of the metadata the display reads, from its Dolby Vision block
  m_dvBridge->UseDisplayManagement(DisplayDolbyVisionDmVersion());
  // Hades: ... and the content mapping v4.0 setting
  DVContentMappingRead();
  // Hades: whether its frames reach the display is found for this native output
  m_dvPresentStall.Reset();
  // (and a frame that cannot take the GUI is told again in it)
  m_dvGuiTargetSaid = false;
  // Hades: the warm-up and the check of the bytes, for this native output (its first frame)
  m_dvWarmed = false;
  m_dvExtraWork = false;
  m_dvVerifyRead = false;
  m_dvVerifyPending = false;
  m_dvVerifyShownCopied = false;
}

void CWinSystemGbmGLESContext::DVProfileChanged()
{
  m_dvProfileChanged = true;
  m_profileMappingsChanged = true;
  m_handChanges.fetch_add(1, std::memory_order_relaxed);
}

void CWinSystemGbmGLESContext::PictureByHandChanged()
{
  // (the mappings are made again with it before the next picture: ProfileMappingsReread(); and the steps after them:
  // LutFor())
  m_profileMappingsChanged = true;
  m_handChanges.fetch_add(1, std::memory_order_relaxed);
}

void CWinSystemGbmGLESContext::HandTell(const char* what, const dvbridge_hdr10_mapping& mapping)
{
  const std::string told = KODI::WINDOWING::GBM::BY_HAND::Told(mapping);
  if (!told.empty())
    CLog::Log(LOGINFO, "Picture by hand: {}: {}", what, told);
}

const CWinSystemGbmGLESContext::FilmByHand& CWinSystemGbmGLESContext::FilmNow(unsigned int video)
{
  const unsigned int changes = m_handChanges.load(std::memory_order_relaxed);
  if (m_film.changes == changes && m_film.video == video)
    return m_film;
  FilmByHand film;
  film.changes = changes;
  film.video = video;
  film.speeds = KODI::WINDOWING::GBM::BY_HAND::SceneSpeeds(video);
  film.peak = KODI::WINDOWING::GBM::BY_HAND::FilmPeak(video);
  film.raisedBlack = KODI::WINDOWING::GBM::BY_HAND::RaisedBlack(video);
  film.leaveBurnt = KODI::WINDOWING::GBM::BY_HAND::LeaveBurnt(video);
  if (film.peak != m_film.peak && (film.peak > 0.0f || video == m_film.video))
    CLog::Log(LOGINFO, "Picture by hand: the peak of the film is {}",
              film.peak > 0.0f ? StringUtils::Format("{:.0f} cd/m2, as the user typed it, whatever its metadata say "
                                                     "(videoscreen.hadesfilmpeak)",
                                                     film.peak)
                               : std::string("the one that its metadata say again"));
  if ((film.speeds.rise != m_film.speeds.rise || film.speeds.fall != m_film.speeds.fall) &&
      (film.speeds.rise > 0.0f || film.speeds.fall > 0.0f))
    CLog::Log(LOGINFO,
              "Picture by hand: within a scene the mapping takes {:.1f} s to follow a brighter picture (0: at once) and "
              "{:.1f} s to follow a dimmer one (0: not until the next scene)",
              film.speeds.rise, film.speeds.fall);
  m_film = film;
  // (the picture of now is drawn again with it)
  if (m_dvConvertBridge)
    m_dvConvertBridge->DrawAgain();
  return m_film;
}

void CWinSystemGbmGLESContext::FilmBlackSeen(unsigned int video, double pts, float dark, bool cut)
{
  using KODI::WINDOWING::GBM::BY_HAND::FilmBlack;
  if (video != m_filmBlackVideo)
  {
    m_filmBlack = {};
    m_filmBlackVideo = video;
    m_filmBlackPts = DVD_NOPTS_VALUE;
    m_filmBlackTold = 0.0f;
  }
  // (a picture drawn again, or the other view of a 3D one)
  if (pts == m_filmBlackPts || pts == DVD_NOPTS_VALUE)
    return;
  const double since = m_filmBlackPts == DVD_NOPTS_VALUE ? -1.0 : (pts - m_filmBlackPts) / DVD_TIME_BASE;
  const bool jump = since < 0.0 || since > 1.0;
  m_filmBlackPts = pts;
  const float black = dvbridge_film_black_next(&m_filmBlack, dark, cut || jump, jump ? 0.0f : static_cast<float>(since));
  m_filmBlackNow = black > 0.0f ? FilmBlack::TAKEN_OUT
                   : !m_filmBlack.any || m_filmBlack.darkest >= DVBRIDGE_FILM_BLACK_LEAST ? FilmBlack::LEARNING
                                                                                         : FilmBlack::TRUE_BLACK;
  if (black != m_filmBlackTold && FilmNow(video).raisedBlack)
  {
    m_filmBlackTold = black;
    CLog::Log(LOGINFO,
              "Picture by hand: the black of the film is {} (videoscreen.hadesraisedblack): the darkest of its {} scenes "
              "and {:.0f} minutes is {:.5f} cd/m2",
              black > 0.0f ? "taken out from here on" : "left as it is again: a picture has a darker one", m_filmBlack.scenes,
              m_filmBlack.seconds / 60.0f, PqToNits(static_cast<double>(m_filmBlack.darkest)));
  }
}

dvbridge_hdr10_mapping CWinSystemGbmGLESContext::WithFilmBlack(const dvbridge_hdr10_mapping& mapping, unsigned int video)
{
  dvbridge_hdr10_mapping made = mapping;
  if (made.enabled && video == m_filmBlackVideo && m_filmBlack.black > 0.0f && FilmNow(video).raisedBlack)
    made.shape.film_black = m_filmBlack.black;
  return made;
}

void CWinSystemGbmGLESContext::FilmPeakInto(unsigned int video, dvbridge_plain& plain)
{
  // (of HDR10 alone: HLG has no peak of its own, and HDR10+ is mapped by what it says of each scene)
  if (plain.sdr != DVBRIDGE_PLAIN_HDR || plain.hlg || plain.hdr10plus.present)
    return;
  m_handHdr10 = video;
  const float peak = FilmNow(video).peak;
  if (!(peak > 0.0f))
    return;
  plain.max_luma = peak;
  if (plain.min_luma >= peak)
    plain.min_luma = 0.0f;
  if (plain.max_cll > peak)
    plain.max_cll = plain.max_fall = 0.0f;
}

KODI::SETTINGS::PROFILES::COMPARE::Route CWinSystemGbmGLESContext::PictureProfileRoute() const
{
  using KODI::SETTINGS::PROFILES::COMPARE::Route;
  if (m_playSummary.GetState() != KODI::UTILS::PLAYBACK_SUMMARY::State::READY)
    return Route::UNKNOWN;
  if (m_outputHandover.HeldHdr10Tunnel())
    return Route::HDR_TUNNEL;
  if (m_dvSignalling && !m_dvMenus)
    return m_outputHandover.HeldLowLatency() ? Route::DV_LOW_LATENCY : Route::DV_STANDARD;
  // (the bridge that draws into the window ends with its renderer: without it, Kodi draws the pictures)
  if (!m_dvConvertBridge)
    return Route::AS_IT_IS;
  const auto* picture = m_conversionCopied ? m_dvConvertBridge->DrawnPictureInfo() : nullptr;
  if (!picture)
    return Route::UNKNOWN;
  if (!picture->mapped)
    return Route::AS_IT_IS;
  const bool sdr = m_dvConvertMapping.target == DVBRIDGE_HDR10_TARGET_SDR;
  if (m_dvConvertMappingPlain)
    return sdr ? Route::HDR_AS_SDR : Route::HDR10_ADAPTED;
  return sdr ? Route::DV_AS_SDR : Route::DV_AS_HDR10;
}

void CWinSystemGbmGLESContext::ProfileMappingsReread()
{
  if (!m_profileMappingsChanged.exchange(false))
    return;
  const auto reread = [](const char* what, const MakeMapping& make, dvbridge_hdr10_mapping& inUse,
                         WithoutProfile& without)
  {
    if (!make || !inUse.enabled)
      return;
    bool profiled = false;
    const dvbridge_hdr10_mapping made =
        KODI::WINDOWING::GBM::MappingWithProfile(inUse, make(false, &profiled));
    without.profiled = profiled;
    without.mapping = profiled
                          ? KODI::WINDOWING::GBM::MappingWithProfile(inUse, make(true, nullptr))
                          : dvbridge_hdr10_mapping{};
    if (dvbridge_hdr10_mapping_same(&made, &inUse))
      return;
    inUse = made;
    CLog::Log(
        LOGINFO,
        "DVBridge: {} follows the picture profile of this video from the next picture: the {} "
        "curve, the trim pass {}, brighter than mastered {}{}, brightness {} and highlight "
        "detail {:.2f} of a plain HDR10 picture",
        what, dvbridge_hdr10_curve_name(made.curve), made.trims ? "on" : "off",
        made.expand == DVBRIDGE_EXPAND_MIDTONES     ? "on the highlights and mid-tones"
        : made.expand == DVBRIDGE_EXPAND_HIGHLIGHTS ? "on the highlights"
                                                    : "off",
        DVBrighterShapeText(made.expand_start, made.expand_held), made.brightness,
        made.highlight_detail);
    HandTell(what, made);
  };
  reread("the mapping to the display", m_dvConvertMake, m_dvConvertMapping, m_dvConvertWithout);
  reread("the mapping of Low-Latency", m_dvLowLatencyMake, m_dvLowLatencyMapping,
         m_dvLowLatencyWithout);
}

void CWinSystemGbmGLESContext::DVProfileReread(bool nextVideo)
{
  // What native output reads of the picture profile of the video when it starts (DVEngineRead() and
  // DVContentMappingRead()), read again: the trims sent, the black lifted and brighter than mastered, as
  // CDVEngineSettings resolves them, and the content mapping v4.0. The rest of the engine is not of a
  // profile. (The mapping of Low-Latency, which Hades makes: ProfileMappingsReread().)
  CDVEngineSettings::Read read;
  // A paused picture of the same serial must be drawn again with the new settings.
  m_dvShown = {};
  DVProfileEngineRead(SettingsNow(), read);
  const CDVEngineSettings resolved = CDVEngineSettings::Resolve(read, CDVEngineSettings::Advanced{});
  m_dvEngine.trims = resolved.trims;
  m_dvEngine.blackLift = resolved.blackLift;
  m_dvEngine.brighter = resolved.brighter;
  m_dvEngine.brighterStart = resolved.brighterStart;
  m_dvEngine.brighterHeld = resolved.brighterHeld;
  if (m_dvBridge)
  {
    m_dvBridge->SendTrims(m_dvEngine.trims);
    m_dvBridge->SetBlackLift(m_dvEngine.blackLift);
    m_dvBridge->SetBrighter(m_dvEngine.brighter);
    m_dvBridge->SetBrighterShape(m_dvEngine.brighterStart, m_dvEngine.brighterHeld);
  }
  DVContentMappingRead();
  CLog::Log(LOGINFO,
            "DVBridge: {}, the trims {}, the black lifted by {} and brighter than mastered {}{}",
            nextVideo ? "the picture settings read for the video that takes native output over"
                      : "a picture profile was chosen for this video: read again",
            m_dvEngine.trims ? "sent" : "not sent", m_dvEngine.blackLift,
            m_dvEngine.brighter == 2   ? "on the highlights and mid-tones"
            : m_dvEngine.brighter == 1 ? "on the highlights"
                                       : "off",
            DVBrighterShapeText(m_dvEngine.brighterStart, m_dvEngine.brighterHeld));
}

void CWinSystemGbmGLESContext::DVContentMappingRead()
{
  // Hades: the content mapping v4.0 setting, with the peak of the display that its automatic choice
  // is made against (videoscreen.hadesdvcm40)
  {
    const auto settings = SettingsNow();
    // (or as the picture profile of the video of now gives it)
    const int mode =
        ProfileInt(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVCM40, DVBRIDGE::VideoNumber(), 0);
    const UTILS::DolbyVideoBlock dv = DVDolbyVideoBlock();
    unsigned int peak = 0;
    if (dv.valid && dv.version == 2)
      peak = dv.targetMaxPq;
    else if (dv.valid && dv.targetMaxNits > 0)
      // (a version 1 block gives cd/m2: as a 12-bit PQ level, SMPTE ST 2084)
      peak = NitsToPqLevel(dv.targetMaxNits);
    // (Hades: what the TV declares, also where a peak is set by hand below: for kodi.log, DVBlackStep.h)
    const unsigned int declaredPeak = peak;
    // Hades: ... or the peak set by hand, for a TV whose Dolby block declares a wrong one
    // (videoscreen.hadesdvcm40manual)
    if (BoolSetting(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVCM40MANUAL, false))
    {
      const int nits = settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVCM40PEAK)
                           ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVCM40PEAK)
                           : 1000;
      const unsigned int declared = peak;
      peak = Cm40Peak(declared, true, nits);
      CLog::Log(LOGINFO,
                "DVBridge: the content mapping v4.0 is decided against a peak of {} cd/m2 set by "
                "hand (videoscreen.hadesdvcm40peak), not the {} that the Dolby block of the TV "
                "declares",
                std::clamp(nits, 40, 4000),
                declared ? StringUtils::Format("{:.0f} cd/m2", UTILS::PqLevelToNits(declared))
                         : std::string("none"));
    }
    m_dvBridge->UseContentMapping(mode, peak, declaredPeak);
  }
}

void CWinSystemGbmGLESContext::DVNativeOutputEnds(bool restored)
{
  m_dvNativeRelink.Ended(); // (Hades: DVRelinkTried() says it again where this end was for the link)
  // Hades: the targets of the levels of the conversion under the GUI (CDVGuiLevel) freed: made again
  // when a frame needs them
  if (m_dvBridge)
    m_dvBridge->ReleaseGui();
  DVGpuTimerReset();
  m_dvPresentStall.Reset();
  // (the restoration is a commit that waits)
  m_dvAheadPending = false;
  m_dvRepeatFlipPending = false;
  m_dvAheadLost = false;
  DVAheadForgetFlip();
  m_dvAheadShown = false;
  m_dvAheadLatencyMs = 0.0f;
  m_dvLagAheadNs = m_dvAvAheadNs = m_dvModelAheadNs = 0; // (Hades: CPresentLag)
  m_dvAheadModeRead = false;
  m_dvAheadGui = -1;
  m_dvStepRead = false;
  m_dvFit = SCREEN_SHAPE::NativeFit::NONE;
  m_dvSmaller.Ended();
  m_dvStepFrame = {};
  m_dvStepFlipFrame = {};
  m_dvPlainDirect = -1;
  if (m_dvAhead.Ended())
    CLog::Log(LOGWARNING,
              "DVBridge: frames could not be presented a frame ahead in several videos in a row: "
              "not tried again until Kodi is started again");
  if (m_dvSignalling)
  {
    LogDVStats("until the end");
    if (DV_TRIAL::IsNative(m_dvTrial.load()))
      NoteDVTrial(false, {});
    m_dvSignalling = false;
    if (restored)
      CLog::Log(LOGINFO, "DVBridge: native Dolby Vision output ended, normal output restored");
    else
      CLog::Log(LOGINFO, "DVBridge: native Dolby Vision output of the video ended; the menus go on in "
                         "Dolby Vision");
  }
  PublishDVInfo(true);
  // Hades: the frames of the bridge ended with the video (GPUPOWER: not 3 s after the last one)
  if (m_gpuPower)
    m_gpuPower->VideoEnded();
  // Hades: the warm-up is made again with the first frame of the next native output
  m_dvWarmed = false;
  m_dvExtraWork = false;
  // Hades: the results of the checks of this native output, and what they took given back
  DVVerifyEnd();
  if (m_dvBridge)
    m_dvBridge->Reset();
}

void CWinSystemGbmGLESContext::DVEngineRead()
{
  // The expert settings of native output (System > Display, "Dolby Vision engine"), with what
  // advancedsettings.xml says: <dvaheadalways>, <dvstepdown>, <dvkeeprepeats>, as before. (Hades: the
  // transport has no override there.)
  // Without the settings, their defaults.
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
  const auto integer = [&settings](const char* id, int fallback = 0)
  { return settings && settings->GetSetting(id) ? settings->GetInt(id) : fallback; };
  CDVEngineSettings::Read read;
  read.path = integer(CSettings::SETTING_VIDEOSCREEN_HADESDVPATHMODE);
  read.ahead = integer(CSettings::SETTING_VIDEOSCREEN_HADESDVAHEADMODE);
  read.step = integer(CSettings::SETTING_VIDEOSCREEN_HADESDVSTEPMODE);
  read.composer = integer(CSettings::SETTING_VIDEOSCREEN_HADESDVCOMPOSER);
  read.transport = integer(CSettings::SETTING_VIDEOSCREEN_HADESDVTRANSPORT,
                           CDVEngineSettings::Read{}.transport);
  read.keepRepeats = !settings ||
                     !settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVKEEPREPEATS) ||
                     settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESDVKEEPREPEATS);
  // Hades: and whether the display is sent the trims (the Dolby Vision group of the settings), the black
  // lifted and brighter than mastered: as the picture profile of the video of now gives them
  DVProfileEngineRead(settings, read);
  read.fineGamut = BoolSetting(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVGAMUTFINE, false);
  // Hades: the form of the metadata sent (to compare with licensed players)
  read.l5Form = integer(CSettings::SETTING_VIDEOSCREEN_HADESDVL5FORM);
  read.levelOrder = BoolSetting(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVLEVELORDER, false);
  read.l254Zero = BoolSetting(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVL254ZERO, false);
  read.l3Neutral = BoolSetting(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVL3NEUTRAL, false);
  read.blackStep = integer(CSettings::SETTING_VIDEOSCREEN_HADESDVBLACKSTEP);
  read.aviBt2020 = BoolSetting(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVAVIBT2020, false);
  CDVEngineSettings::Advanced fromFile;
  if (advanced)
  {
    fromFile.aheadAlways = advanced->m_videoDVAheadAlways;
    fromFile.stepDown = advanced->m_videoDVStepDown;
    fromFile.keepRepeats = advanced->m_videoDVKeepRepeats;
    fromFile.ccmComposer = AdvancedCCMComposer(*advanced);
  }
  m_dvEngine = CDVEngineSettings::Resolve(read, fromFile);
  m_dvKeepRepeats = m_dvEngine.keepRepeats;
  // Hades: how a kept picture is paced in this native output: by the vblanks, or, where
  // advancedsettings.xml asks for it (video/dvkeepbycommit), by a commit of the same picture
  const bool keepByCommit = advanced && advanced->m_videoDVKeepByCommit;
  m_dvKeep.Begin(keepByCommit);
  if (keepByCommit && m_dvKeepRepeats)
    CLog::Log(LOGINFO, "DVBridge: a picture that is kept on the screen is committed again, its "
                       "commit waiting for its flip (advancedsettings.xml: dvkeepbycommit)");
  // the composition of the pictures that the bridge prepares from now on, and their transport
  if (m_dvBridge)
  {
    m_dvBridge->UseComposer(m_dvEngine.ccmComposer);
    m_dvBridge->UseSourceTransport(m_dvEngine.sourceTransport);
    m_dvBridge->UseIpt(m_dvEngine.ipt);
    m_dvBridge->SendTrims(m_dvEngine.trims);
    m_dvBridge->UseGamutTable(m_dvEngine.fineGamut);
    m_dvBridge->SetMetadataForm(static_cast<int>(m_dvEngine.l5Form), m_dvEngine.levelOrder,
                                m_dvEngine.l254Zero, m_dvEngine.l3Neutral);
    m_dvBridge->SetBlackStep(m_dvEngine.blackStep);
    m_dvBridge->SetBlackLift(m_dvEngine.blackLift);
    m_dvBridge->SetBrighter(m_dvEngine.brighter);
    m_dvBridge->SetBrighterShape(m_dvEngine.brighterStart, m_dvEngine.brighterHeld);
  }
  // in the log the first time, and when they change
  if (!m_dvEngineTold || !(m_dvEngine == m_dvEngineLogged))
  {
    m_dvEngineTold = true;
    m_dvEngineLogged = m_dvEngine;
    CLog::Log(LOGINFO, "DVBridge: the engine of native Dolby Vision output is set to: {}{}",
              m_dvEngine.Describe(),
              m_dvEngine.Automatic() ? " (all automatic)" : "");
  }
}

void CWinSystemGbmGLESContext::DVLearnBegin()
{
  if (m_dvLearnBegun)
    return;
  m_dvLearnBegun = true;
  // The way of drawing: as the setting gives it (nothing is measured meanwhile), else measured, on
  // a copy where what is found is not to be kept
  const CDVPathChoice::Mode mode = m_dvEngine.path == CDVEngineSettings::Path::DIRECT
                                       ? CDVPathChoice::Mode::DIRECT
                                   : m_dvEngine.path == CDVEngineSettings::Path::COMPOSED
                                       ? CDVPathChoice::Mode::COMPOSED
                                       : CDVPathChoice::Mode::AUTOMATIC;
  m_dvPath.Begin(mode == CDVPathChoice::Mode::AUTOMATIC && !m_dvEngine.PathKept());
  for (auto& path : m_dvPath.Now())
    path.SetMode(mode);
  // ... and the fidelity step-down, on a copy where what is found is not to be kept (with a level
  // set it is not asked at all)
  m_dvStep.Begin(!m_dvEngine.StepKept());
}

void CWinSystemGbmGLESContext::HoldGpuClock(bool video)
{
  if (!m_gpuClock)
    return;
  const auto component = CServiceBroker::GetSettingsComponent();
  const bool wanted = video && component && component->GetAdvancedSettings()->m_videoGpuClockFloor;
  if (wanted || m_gpuClockHeld)
    m_gpuClock->Set(m_gpuClockCard, wanted);
  m_gpuClockHeld = wanted;
}

bool CWinSystemGbmGLESContext::SetVideoOutput(const VideoPicture* picture)
{
  HoldGpuClock(picture != nullptr);
  SdrMenusEnd();
  CLog::Log(LOGDEBUG, "DVBridge: output transition picture={} dv_requested={} state_captured={}",
            picture != nullptr, DVBridgeRequested(picture), m_outputHandover.HoldsOutput());
  // Hades: the menus in HDR10 (CHdr10Menus): a video that goes out in HDR10 takes the output from them, and any
  // other one ends them before its output is set up
  if (picture)
    Hdr10MenusVideoStarts(*picture);
  // Hades: ... and an SDR video that went out in HDR10 (CSdrAsHdr10): its renderer ends, or sets up another output
  m_sdrAsHdr10 = false;
  m_sdrAsHdr10Shown = "";
  // Hades: whether the output of a video is set up (CDVStartSignal)
  m_videoOutputUp = picture != nullptr;
  // Hades: ... and that one is (its first seconds are no steady playback: CLostFrames)
  if (picture)
    m_videoOutputs.fetch_add(1, std::memory_order_relaxed);
  // Hades: no renderer has decided on a 3D LUT for this video yet (each one does as it draws its first picture)
  {
    std::unique_lock lock(m_lutLock);
    m_lutNow = {};
    m_handNow = {};
  }
  // Hades: the output of a video goes (its renderer ends): the end of its HDR signalling may wait
  // for the change of mode that follows (CModeChangeHold, STOP)
  if (!picture)
    HoldEndOfVideo();
  // Hades: ... and nothing that the conversion of its pictures made stays engaged for the menus
  // (PresentRender()); a video that begins takes that back
  m_dvConvertRelease = !picture;
  // Hades: the menus in Dolby Vision (CDVMenus): a video whose renderer draws natively, in the surface of the
  // menus, in the signal that they go out in (Standard, Low-Latency, the HDMI 1.4b signalling), takes the output
  // over from them: nothing is restored, and the TV keeps its picture mode
  if (picture && m_dvMenus && !m_outputHandover.HeldHdr10Tunnel() &&
      CDVModeMove::HandsOver(m_outputHandover.HoldsOutput(), true, m_dvRendererNative,
                             VideoOutputKeepsSurface(picture), true, !HeldSignalIsNow()))
  {
    DVMenusHandToVideo();
    return CWinSystemGbmEGLContext::SetVideoOutput(picture);
  }
  // Hades: an SDR video that goes out in Dolby Vision with the menus (videoscreen.hadesdvsdrvideo): its renderer
  // asked for it and draws it under their GUI, and the output keeps the surface of the transport for it
  // (CDVMenus::CarriesSdr()): nothing is restored, and the TV keeps its picture mode
  if (picture && m_dvMenus && m_dvMenusSdrAsked)
  {
    CDVMenus::Sdr v;
    v.open = SdrInDVMenus(*picture);
    v.signal = v.sdr = v.primaries = v.mono = true; // (SdrInDVMenus() asked them)
    v.drawn = !m_dvRendererNative;
    v.surface = v.open && VideoOutputKeepsSurface(picture);
    if (CDVMenus::CarriesSdr(v))
    {
      DVMenusCarrySdr(*picture);
      const bool set = CWinSystemGbmEGLContext::SetVideoOutput(picture);
      m_dvMenusSdrAsked = false;
      return set;
    }
  }
  // (any other output: an SDR video that they carried has gone, or another one ends them below)
  m_dvMenusSdrAsked = false;
  m_dvMenusSdr = false;
  // Hades: the renderer of the next video, configured while native output keeps the output
  // (the end of the video before waits for a change of mode, or a move kept it for this video):
  // where it draws natively in the same output surface, its frames go on in the transport, and
  // nothing is restored (CDVModeMove::HandsOver())
  // (Hades: or the output set up with the Dolby Vision signal for this video, CDVStartSignal)
  if (const bool waiting = m_dvEndDeferred || m_dvHandOver || m_dvStartWaits;
      picture && waiting &&
      CDVModeMove::HandsOver(m_outputHandover.HoldsOutput(), true, m_dvRendererNative,
                             VideoOutputKeepsSurface(picture), waiting, !HeldSignalIsNow()))
  {
    const bool started = m_dvStartWaits.exchange(false);
    m_dvEndDeferred = false;
    m_dvHandOver = false;
    // Hades: what this output read of a picture profile when it started is that of the video before,
    // or of none where it started with the change of mode: the profile of a video is decided with its
    // first picture (CVideoPlayerVideo::OutputPicture()), before its renderer is set up here. Read for
    // this video, with any profile chosen by hand for it until now, as DVMenusHandToVideo() does.
    m_dvProfileChanged = false;
    DVProfileReread(true);
    // (the GUI is composed into the picture again: the renderer that went turned that off)
    // (Hades: and into PQ, never as the SDR of BT.2020 or DCI-P3 of another video)
    if (!m_guiCompositing || !m_compositeShader || m_compositeSdrWide)
    {
      m_compositeShader.reset();
      SetGuiCompositing(AVCOL_TRC_SMPTE2084);
    }
    if (started)
    {
      m_dvStart.Taken();
      CLog::Log(LOGINFO,
                "DVBridge: the renderer of the video took the Dolby Vision signal set up with its "
                "change of mode, {:.0f} ms after it went out: its first frame goes out in the "
                "transport, with no modeset",
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                          m_dvStartAt)
                    .count());
    }
    else
      CLog::Log(LOGINFO, "DVBridge: native Dolby Vision output goes on with the next video{}",
                m_dvMovePending ? ", whose mode its next frame carries" : "");
    return CWinSystemGbmEGLContext::SetVideoOutput(picture);
  }
  // Hades: a video that goes out in another Dolby Vision signal than the one that native output
  // holds the output in (CDVModeMove::HandsOver()): restored below, and it starts its own
  if (picture && (m_dvEndDeferred || m_dvHandOver) && m_outputHandover.HoldsOutput() &&
      !HeldSignalIsNow())
    CLog::Log(LOGINFO,
              "DVBridge: the next video goes out in another Dolby Vision signal than native output "
              "does now (the settings of Low-Latency and of the HDMI 1.4b signalling are read again "
              "as a video starts): the ordinary output is restored first, and it starts its own");
  // Hades: a renderer that does not take the output set up for its video (CDVStartSignal): it does
  // not draw natively, or it makes another output surface; restored below, before its own output
  if (picture && m_dvStartWaits)
  {
    m_dvStart.NotTaken();
    CLog::Log(LOGWARNING,
              "DVBridge: the renderer of the video does not take the Dolby Vision signal set up "
              "for it ({}): the ordinary output is restored first{}",
              m_dvRendererNative ? "it makes another output surface" : "it does not draw natively",
              m_dvStart.Off() ? " (the signal is not set up so again until Kodi is started again)"
                              : "");
  }
  // Restore with the current surface before EGL replaces its buffers. (Hades: not when a video has
  // stopped and its restoration waits for the change of mode that follows, while the window keeps
  // its surface: see EndDVBridgeAfterVideo().)
  // (Hades: nor when the output went back to the menus in Dolby Vision at the end of the video:
  // DVMenusAfterVideo())
  if (m_outputHandover.HoldsOutput() &&
      !((m_dvEndDeferred || m_dvMenus) && !picture && VideoOutputKeepsSurface(picture)) &&
      !EndDVBridge())
    return false;
  return CWinSystemGbmEGLContext::SetVideoOutput(picture);
}

unsigned int CWinSystemGbmGLESContext::GetCaptureFramebuffer(int& width, int& height)
{
  // Only a frame that was composed has its picture there: one drawn directly exists as the
  // transport only. RenderDVBridge() composes the frame that a capture waits for.
  if (!m_outputHandover.HoldsOutput() || !m_dvFrame || !m_dvBridge || !m_dvBridge->Composable())
    return 0;
  // Hades: the capture reads the whole picture (it may have been made where the GUI reaches only)
  if (!m_dvBridge->CompletePicture())
    return 0;
  width = m_dvRaster.width;
  height = m_dvRaster.height;
  return m_dvBridge->GetPQFramebuffer();
}

bool CWinSystemGbmGLESContext::SentPicture(HADES_SCOPES::OutputSource& out, int width, int height) const
{
  dvbridge_sent sent;
  if (!HasCaptureFramebuffer() || !m_dvFrame || !m_dvBridge || !m_dvBridge->Sent(sent) || sent.raster[0] != width ||
      sent.raster[1] != height)
    return false;
  using Kind = HADES_SCOPES::OutputSource::Kind;
  const auto copy = [](const auto& from, auto& to) { std::ranges::copy(from, to.begin()); };
  copy(sent.to_rgb, out.sent.toRgb);
  copy(sent.offset, out.sent.offset);
  copy(sent.lms, out.sent.lms);
  copy(sent.black, out.sent.black);
  copy(sent.active, out.sent.active);
  copy(sent.brighter, out.sent.brighter);
  out.sent.affine = sent.affine != 0;
  out.sent.lift = sent.black_lift;
  if (sent.packed)
  {
    // (in the window's buffer until it is swapped)
    out.kind = Kind::PACKED;
    out.framebuffer = 0;
    out.height = sent.raster[1];
    return true;
  }
  if (sent.luma)
  {
    out.kind = Kind::PLANES;
    out.luma = sent.luma;
    out.rows = sent.rows;
    out.planeX = sent.picture[0];
    out.planeY = sent.picture[1];
    return true;
  }
  out.kind = Kind::PICTURE;
  out.texture = sent.rgb;
  out.framebuffer = m_dvBridge->GetPQFramebuffer();
  out.topFirst = true;
  return out.framebuffer != 0;
}

// Hades: HDR10 measured as Dolby Vision (videoscreen.hadesdvfromhdr10, dvbridge_measured.h). The
// pictures are measured on the GPU, ahead of their presentation where the renderer has them queued
// (DVMeasurePicture(), from CRenderManager::Render()), and read back when the GPU has finished them,
// without waiting; the metadata of a picture are made when it is presented, from what is measured of
// it, of the pictures before it and of those after it that are measured already: a scene cut seen
// there refreshes the scene on the cut's first picture. A picture not measured in time keeps what was
// sent last; before anything is measured, the decoder's metadata (level 1 from the static metadata).
void CWinSystemGbmGLESContext::DVMeasureFree::operator()(dvbridge_measure* m) const
{
  dvbridge_measure_destroy(m);
}

void CWinSystemGbmGLESContext::DVMeasuredFree::operator()(dvbridge_measured* m) const
{
  dvbridge_measured_destroy(m);
}

bool CWinSystemGbmGLESContext::DVMeasureReady()
{
  if (m_dvMeasureRestart)
  {
    m_dvMeasureRestart = false;
    ++m_dvMeasureEpoch;
    m_dvMeasureSubmitted.clear();
    m_dvMeasuredPts = DVD_NOPTS_VALUE;
    dvbridge_measure_reset(m_dvMeasure.get());
    dvbridge_measured_reset(m_dvMeasured.get(), false);
  }
  if (!m_dvMeasured)
  {
    // Hades: the level 1 average sent as measured, without dovi_tool's floor of content mapping v2.9
    // (819 codes), where advancedsettings.xml asks for it (<video><dvmeasurednoavgfloor>true
    // </dvmeasurednoavgfloor></video>): an expert switch, off by default, to judge on a display with
    // dark scenes (Dolby's own analysis writes averages under that floor)
    dvbridge_measured_params params = dvbridge_measured_default_params;
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
    const bool noFloor = advanced && advanced->m_videoDVMeasuredNoAvgFloor;
    if (noFloor)
      params.avg_floor = 0;
    m_dvMeasured.reset(dvbridge_measured_create(&params));
    if (noFloor && m_dvMeasured)
      CLog::Log(LOGINFO, "DVBridge: HDR10 sent as Dolby Vision measured from the picture: the level 1 "
                         "average goes out as measured, without dovi_tool's floor of 819, as "
                         "advancedsettings.xml asks (dvmeasurednoavgfloor)");
  }
  if (!m_dvMeasure && !m_dvMeasureFailed)
  {
    m_dvMeasure.reset(dvbridge_measure_create());
    if (!m_dvMeasure)
    {
      m_dvMeasureFailed = true;
      DVBRIDGE::MeasurementFailed();
      CLog::Log(LOGERROR, "DVBridge: the measurement of HDR10 pictures could not be set up: they "
                          "go out with the metadata of their static metadata; HDR10+ sent as Dolby "
                          "Vision is not filled where its statistics are missing (as before)");
    }
  }
  return m_dvMeasure && m_dvMeasured;
}

// Hades: level 5 offsets that say bars where the picture has content (dvbridge_l5check.h). Native output only, where
// the offsets blank the rows they say are bars. A few pictures of the video are measured on the GPU as HDR10 measured
// as Dolby Vision measures its pictures (P010: the measurement reads the 10 bits at the top of 16), and what the GPU
// finished is collected at a later frame, without waiting. Any other picture asks nothing of the GPU.
// Hades: the offsets and the bars that they make are read from the metadata of the frame prepared as the serializer
// reads them (dvbridge_l5_area()), in samples of the picture: so whatever view it is drawn through (the zoom to the
// active area draws it through one, and was not measured), and also where they are left aside (the bars that they would
// make: the count goes on, to take them again). And the band between the two readings of the offsets is measured where a
// picture has one (an HD stream: dvbridge_l5check.h), to read them as offsets of the picture where its pictures say so.
void CWinSystemGbmGLESContext::DVCheckL5(const CDVBridgeGLES::Layer& layer,
                                         const CDVMetadataBuffer& metadata,
                                         bool skip)
{
  if (m_dvL5InFlight && m_dvL5Measure)
    m_dvL5InFlight = dvbridge_measure_collect(
        m_dvL5Measure.get(), [](const dvbridge_measured_raw* raw, uint64_t tag, void* context)
        { static_cast<CWinSystemGbmGLESContext*>(context)->DVL5Measured(raw, tag); }, this);
  // (the video of the picture; one without a number is not measured)
  if (!layer.video)
    return;
  // (Hades: not a picture of HLG sent as Dolby Vision: its level 5 is measured from its own
  // picture)
  if (layer.baseTransfer == DVBRIDGE_BASE_HLG_TO_PQ)
    return;
  dvbridge_l5check_video(&m_dvL5Check, layer.video);
  if (!m_dvFrame || skip || layer.layout != DVBRIDGE_P010 || m_dvL5MeasureFailed || !m_dvBridge)
    return;
  // the bars of the reading taken without a measurement (smaller) and of the offsets read as offsets of the picture
  // (given), left, right, top, bottom; none (offsets 0) without a level 5 block
  unsigned int offsets[4] = {}, smaller[4] = {}, given[4] = {};
  int area[4] = {};
  const bool block = !dvbridge_l5_area(metadata.Data(), metadata.Size(), layer.width, layer.height,
                                       false, area, nullptr, offsets);
  if (!block)
    std::fill(offsets, offsets + 4, 0u);
  const auto barsOf = [&layer](const int a[4], unsigned int bars[4])
  {
    bars[0] = static_cast<unsigned int>(a[0]);
    bars[1] = static_cast<unsigned int>(layer.width - a[2]);
    bars[2] = static_cast<unsigned int>(a[1]);
    bars[3] = static_cast<unsigned int>(layer.height - a[3]);
  };
  if (block)
  {
    barsOf(area, smaller);
    if (dvbridge_l5_offsets_area(layer.width, layer.height, offsets, true, area))
      std::copy(smaller, smaller + 4, given);
    else
      barsOf(area, given);
  }
  // (another value of the offsets: a count of its own, and the decision of the one before ends)
  unsigned int before[4];
  std::copy(m_dvL5Check.offsets, m_dvL5Check.offsets + 4, before);
  if (dvbridge_l5check_value(&m_dvL5Check, offsets))
  {
    m_dvBridge->IgnoreL5(m_dvL5Check.video, before, nullptr);
    CLog::Log(
        LOGINFO,
        "DVBridge: the level 5 offsets of this video changed ({} {} {} {} to {} {} {} {}): the "
        "ones left aside are no longer, and the new ones are checked on their own",
        before[0], before[1], before[2], before[3], offsets[0], offsets[1], offsets[2], offsets[3]);
  }
  dvbridge_l5check_band(&m_dvL5Check, block ? smaller : nullptr, block ? given : nullptr);
  if (m_dvL5Check.band.now && !m_dvL5Check.band.said)
  {
    m_dvL5Check.band.said = true;
    CLog::Log(
        LOGINFO,
        "DVBridge: the level 5 offsets of this video ({} {} {} {}) can be read two ways in its "
        "{}x{} picture: as those of a 3840x2160 master that it was scaled or cropped from, bars "
        "of {} {} {} {} samples (left, right, top, bottom), or as its own, as ETSI GS CCM 001 "
        "counts them, bars of {} {} {} {}. The smaller are taken, and a few pictures are "
        "measured to tell which the video's are",
        offsets[0], offsets[1], offsets[2], offsets[3], layer.width, layer.height, smaller[0],
        smaller[1], smaller[2], smaller[3], given[0], given[1], given[2], given[3]);
  }
  // (the bars that the serializer takes: those of the reading decided for the video)
  const unsigned int* bars = m_dvL5Check.band.decided ? given : smaller;
  const auto* dovi = reinterpret_cast<const AVDOVIMetadata*>(metadata.Data());
  const bool refresh = dovi && metadata.Size() >= sizeof(AVDOVIMetadata) &&
                       av_dovi_get_color(dovi)->scene_refresh_flag;
  const double t = layer.pts / DVD_TIME_BASE;
  // (both asked: each keeps its own times)
  const bool wanted = dvbridge_l5check_wanted(&m_dvL5Check, t, refresh, bars);
  const bool bandWanted = dvbridge_l5check_band_wanted(&m_dvL5Check, t, refresh);
  if (!wanted && !bandWanted)
    return;
  if (!m_dvL5Measure)
  {
    m_dvL5Measure.reset(dvbridge_measure_create());
    if (!m_dvL5Measure)
    {
      m_dvL5MeasureFailed = true;
      CLog::Log(LOGWARNING,
                "DVBridge: the measurement of Dolby Vision pictures against their level 5 "
                "offsets could not be set up: the offsets are taken as they are (as before)");
      return;
    }
  }
  const int window[2] = {0, layer.width / 2};
  if (dvbridge_measure_submit(m_dvL5Measure.get(), layer.planes[0].texture, layer.planes[1].texture,
                              layer.width, layer.height, window, layer.pts, layer.video))
  {
    dvbridge_l5check_submitted(&m_dvL5Check, t, layer.pts, bars, layer.width, layer.height);
    ++m_dvL5InFlight;
  }
}

void CWinSystemGbmGLESContext::DVL5Measured(const dvbridge_measured_raw* raw, uint64_t tag)
{
  if (!raw || tag != m_dvL5Check.video)
    return;
  int band = 0;
  const int change =
      dvbridge_l5check_result(&m_dvL5Check, raw, raw->pts, raw->pts / DVD_TIME_BASE, &band);
  const dvbridge_l5check& c = m_dvL5Check;
  // Hades: the reading of the offsets of the video (the band between the two, dvbridge_l5check.h)
  if (band && m_dvBridge)
  {
    const dvbridge_l5band& b = c.band;
    if (band > 0)
      CLog::Log(LOGINFO,
                "DVBridge: the level 5 offsets of this video are read as offsets of its {}x{} "
                "picture, as ETSI GS CCM 001 counts them: {} measured pictures ({:.1f} s to "
                "{:.1f} s) have the band between that reading and the one of a 3840x2160 master "
                "black, with picture next to it, and none has picture across it. Bars of {} {} {} "
                "{} samples (left, right, top, bottom) in place of {} {} {} {}: the display is "
                "sent the whole bars, and the zoom to the active area takes them",
                b.at_w, b.at_h, b.bars, b.bars_first, b.bars_last, b.at_given[0], b.at_given[1],
                b.at_given[2], b.at_given[3], b.at_smaller[0], b.at_smaller[1], b.at_smaller[2],
                b.at_smaller[3]);
    else
      CLog::Log(
          LOGINFO,
          "DVBridge: the level 5 offsets of this video are read again as before, the smaller of "
          "the two readings, for the rest of the video: the picture measured at {:.1f} s has "
          "picture across the band between bars of {} {} {} {} and of {} {} {} {} samples (left, "
          "right, top, bottom) of its {}x{} picture",
          b.at, b.at_smaller[0], b.at_smaller[1], b.at_smaller[2], b.at_smaller[3], b.at_given[0],
          b.at_given[1], b.at_given[2], b.at_given[3], b.at_w, b.at_h);
    m_dvBridge->ReadL5OfPicture(c.video, band > 0);
  }
  else if (c.band.picture && !c.band.decided && !c.band.said_picture)
  {
    // (the first picture across the band before any decision: the smaller reading stays, and it is
    // said once)
    m_dvL5Check.band.said_picture = true;
    CLog::Log(
        LOGINFO,
        "DVBridge: the level 5 offsets of this video stay read as those of a 3840x2160 master (the "
        "smaller bars): the picture measured at {:.1f} s has picture across the band between the "
        "two readings",
        c.band.at);
  }
  if (!change || !m_dvBridge)
    return;
  if (change > 0)
    CLog::Log(
        LOGWARNING,
        "DVBridge: the level 5 offsets of this video ({} {} {} {}) make bars of {} {} {} {} "
        "samples "
        "(left, right, top, bottom) in its {}x{} picture, and {} of the {} pictures measured with "
        "them have picture across a band ({:.1f} s to {:.1f} s; in the last one, rows or columns "
        "of "
        "the picture in each band: {}/{} {}/{} {}/{} {}/{}): they are left aside while they come",
        c.offsets[0], c.offsets[1], c.offsets[2], c.offsets[3], c.last_bars[0], c.last_bars[1],
        c.last_bars[2], c.last_bars[3], c.width, c.height, c.contradicted, c.measured,
        c.contradicted_first, c.contradicted_last, c.last_rows[0], c.last_rows[1], c.last_rows[2],
        c.last_rows[3], c.last_rows[4], c.last_rows[5], c.last_rows[6], c.last_rows[7]);
  else
    CLog::Log(
        LOGINFO,
        "DVBridge: the level 5 offsets of this video ({} {} {} {}) are taken again: {} of the {} "
        "pictures measured with them have picture across a band, half or fewer",
        c.offsets[0], c.offsets[1], c.offsets[2], c.offsets[3], c.contradicted, c.measured);
  m_dvBridge->IgnoreL5(c.video, c.offsets,
                       change > 0 ? "measured pictures have picture across a band that they make"
                                  : nullptr);
}

bool CWinSystemGbmGLESContext::DVMeasurePicture(const CDVBridgeGLES::Layer& layer)
{
  if (!m_dvBridge || !m_outputHandover.HoldsOutput() || layer.layout != DVBRIDGE_P010 ||
      !DVMeasureReady())
    return false;
  if (std::find(m_dvMeasureSubmitted.begin(), m_dvMeasureSubmitted.end(), layer.pts) !=
      m_dvMeasureSubmitted.end())
    return true;
  int window[2];
  dvbridge_measured_window(m_dvMeasured.get(), layer.width / 2, window);
  // (Hades: an HLG picture is measured as the PQ picture that goes out:
  // dvbridge_measure_submit_ex())
  if (!dvbridge_measure_submit_ex(m_dvMeasure.get(), layer.planes[0].texture,
                                  layer.planes[1].texture, layer.width, layer.height, window,
                                  layer.pts, m_dvMeasureEpoch,
                                  layer.baseTransfer == DVBRIDGE_BASE_HLG_TO_PQ))
    return false;
  m_dvMeasureSubmitted.push_back(layer.pts);
  if (m_dvMeasureSubmitted.size() > 64)
    m_dvMeasureSubmitted.pop_front();
  return true;
}

void CWinSystemGbmGLESContext::DVMeasuredMetadata(const CDVBridgeGLES::Layer& layer,
                                                  CDVMetadataBuffer& metadata)
{
  if (!DVMeasureReady())
    return;
  // a jump of the video (a seek): what was measured of the pictures around it says nothing of the
  // ones after it (the active area of the stream stays)
  const double gap = layer.duration > 0 ? 24 * layer.duration : 0;
  if (m_dvMeasuredPts != DVD_NOPTS_VALUE &&
      (layer.pts < m_dvMeasuredPts || (gap > 0 && layer.pts > m_dvMeasuredPts + gap)))
  {
    ++m_dvMeasureEpoch;
    m_dvMeasureSubmitted.clear();
    dvbridge_measure_reset(m_dvMeasure.get());
    dvbridge_measured_reset(m_dvMeasured.get(), true);
  }
  m_dvMeasuredPts = layer.pts;
  // (this picture, where it was not measured ahead: what it shows comes with the pictures after it)
  DVMeasurePicture(layer);
  dvbridge_measure_collect(
      m_dvMeasure.get(),
      [](const dvbridge_measured_raw* raw, uint64_t tag, void* context)
      {
        auto* self = static_cast<CWinSystemGbmGLESContext*>(context);
        dvbridge_measured_picture picture;
        if (tag == self->m_dvMeasureEpoch &&
            dvbridge_measured_reduce(self->m_dvMeasured.get(), raw, &picture))
          dvbridge_measured_add(self->m_dvMeasured.get(), &picture);
      },
      this);
  dvbridge_measured_l1 l1;
  const bool measured = dvbridge_measured_take(m_dvMeasured.get(), layer.pts, &l1);
  ++m_dvMeasureFrames;
  m_dvMeasureLate += !measured;
  m_dvMeasureCuts += measured && l1.refresh;
  if (NativeDVLowLatency())
    FilmBlackSeen(DVBRIDGE::VideoNumber(), layer.pts, l1.own_dark, l1.refresh);
  if (m_dvMeasureFrames % 240 == 0)
    CLog::Log(LOGINFO,
              "DVBridge: HDR10 measured as Dolby Vision: {} of the last 240 pictures not measured in "
              "time, {} scene cuts; level 1 {}/{}/{}, active area {} {} {} {}",
              m_dvMeasureLate, m_dvMeasureCuts, l1.min_pq, l1.avg_pq, l1.max_pq, l1.area[0], l1.area[1],
              l1.area[2], l1.area[3]);
  if (m_dvMeasureFrames % 240 == 0)
    m_dvMeasureLate = m_dvMeasureCuts = 0;
  if (!l1.measured || !metadata.Data())
    return;
  std::vector<uint8_t> copy(metadata.Data(), metadata.Data() + metadata.Size());
  CDVMetadataBuffer made;
  if (dvbridge_measured_apply(reinterpret_cast<AVDOVIMetadata*>(copy.data()), copy.size(), &l1) &&
      made.Assign(copy.data(), copy.size()))
    metadata = made;
}

// Hades: HDR10+ sent as Dolby Vision where the stream's statistics are missing (CDVHdr10PlusFill):
// a picture whose HDR10+ metadata give no level 1 block, or that has none, was measured on the GPU
// (VideoPicture::doviMeasured: ahead of its presentation where the renderer has it queued, as for
// HDR10 measured as Dolby Vision); here, as it is presented, CDVHdr10PlusFill says what goes out
// with it: the metadata the decoder made of its own statistics, or for a scene without them the
// level 1 block that the measurement makes (dvbridge_measured_take(),
// dvbridge_measured_take_cut()). A picture of its own statistics is not measured, and its metadata
// change only to carry a scene refresh after measured ones.
static_assert(CDVHdr10PlusFill::OWN == DVBRIDGE_HDR10PLUS_OWN &&
                  CDVHdr10PlusFill::INCOMPLETE == DVBRIDGE_HDR10PLUS_INCOMPLETE &&
                  CDVHdr10PlusFill::NONE == DVBRIDGE_HDR10PLUS_NONE &&
                  CDVHdr10PlusFill::KIND == DVBRIDGE_HDR10PLUS_KIND &&
                  CDVHdr10PlusFill::CUT == DVBRIDGE_HDR10PLUS_CUT,
              "CDVHdr10PlusFill takes what dvbridge_hdr10plus_next_of() says");

namespace
{
// the level 1 block of Dolby Vision metadata (an AVDOVIMetadata of FFmpeg)
bool Level1Of(const CDVMetadataBuffer& metadata, unsigned int l1[3])
{
  const auto* m = reinterpret_cast<const AVDOVIMetadata*>(metadata.Data());
  const size_t size = metadata.Size();
  if (!m || size < sizeof(*m) || m->num_ext_blocks < 0 ||
      m->num_ext_blocks > AV_DOVI_MAX_EXT_BLOCKS ||
      (m->num_ext_blocks &&
       m->ext_block_offset + static_cast<size_t>(m->num_ext_blocks) * m->ext_block_size > size))
    return false;
  for (int i = 0; i < m->num_ext_blocks; ++i)
  {
    const AVDOVIDmData* e = av_dovi_get_ext(m, i);
    if (e->level == 1)
    {
      l1[0] = e->l1.min_pq;
      l1[1] = e->l1.max_pq;
      l1[2] = e->l1.avg_pq;
      return true;
    }
  }
  return false;
}
} // namespace

void CWinSystemGbmGLESContext::DVHdr10PlusFillTell(const char* when)
{
  const CDVHdr10PlusFill::Counts& c = m_dvFill.GetCounts();
  if (!c.incompleteScenes && !c.withoutScenes && !c.gapPictures)
    return; // (every picture of its own statistics: nothing to tell)
  CLog::Log(LOGINFO,
            "DVBridge: HDR10+ sent as Dolby Vision, {}: {} scenes went out with the metadata of "
            "their own HDR10+ statistics and {} with a level 1 block measured from the picture ({} "
            "of HDR10+ metadata without statistics, {} stretches without HDR10+ metadata; {} more "
            "scene cuts found by the measurement; {} of the stretches measured after {} pictures "
            "without HDR10+ in a scene of HDR10+); {} pictures with a measured level 1, {} with "
            "the last one sent (their scene not measured yet), {} without statistics of their own "
            "that kept their HDR10+ scene's; now {}",
            when, c.hdr10PlusScenes, c.incompleteScenes + c.withoutScenes, c.incompleteScenes,
            c.withoutScenes, c.measuredCuts, c.longGaps, CDVHdr10PlusFill::GAP_MAX,
            c.measuredPictures, c.keptPictures, c.gapPictures,
            m_dvFill.GetSource() == CDVHdr10PlusFill::Source::MEASURED    ? "measured"
            : m_dvFill.GetSource() == CDVHdr10PlusFill::Source::HDR10PLUS ? "from HDR10+"
                                                                          : "no scene");
}

void CWinSystemGbmGLESContext::DVHdr10PlusMetadata(const CDVBridgeGLES::Layer& layer,
                                                   CDVMetadataBuffer& metadata,
                                                   unsigned int kind)
{
  if (m_dvFillRestart.exchange(false))
  {
    DVHdr10PlusFillTell("as the video ended");
    m_dvFill.Reset();
    m_dvFill.ResetCounts();
    m_dvFillPts = DVD_NOPTS_VALUE;
    m_dvFillFrames = 0;
    m_dvFillTold = false;
    m_dvFillHaveLast = false;
  }
  // Hades: where the measurement cannot be had, nothing is filled (DVBRIDGE::Hdr10PlusFillFor()):
  // the picture goes out as the decoder made it, as before the filling (a picture without
  // statistics of its own, the metadata made last; the decoder no longer marks the next ones)
  if (!DVBRIDGE::Hdr10PlusFillFor(true, DVBRIDGE::MeasurementUnavailable()))
    return;
  CDVHdr10PlusFill::Out out;
  // (the picture drawn again, paused or kept: what went out with it the first time)
  const bool again = m_dvFillHaveLast && layer.pts == m_dvFillPts;
  if (again)
    out = m_dvFillLast;
  // a jump of the video (a seek): no scene goes on, and what was measured of the pictures around
  // it says nothing of those after it (the active area of the stream stays)
  const double gap = layer.duration > 0 ? 24 * layer.duration : 0;
  if (!again && m_dvFillPts != DVD_NOPTS_VALUE &&
      (layer.pts < m_dvFillPts || (gap > 0 && layer.pts > m_dvFillPts + gap)))
  {
    m_dvFill.Reset();
    if (m_dvMeasure && m_dvMeasured)
    {
      ++m_dvMeasureEpoch;
      m_dvMeasureSubmitted.clear();
      dvbridge_measure_reset(m_dvMeasure.get());
      dvbridge_measured_reset(m_dvMeasured.get(), true);
    }
  }
  m_dvFillPts = layer.pts;
  if (!again)
  {
    const CDVHdr10PlusFill::Take take = m_dvFill.Before(kind);
    CDVHdr10PlusFill::Measured measured;
    if (take != CDVHdr10PlusFill::Take::NONE && DVMeasureReady())
    {
      // (this picture, where it was not measured ahead)
      DVMeasurePicture(layer);
      dvbridge_measure_collect(
          m_dvMeasure.get(),
          [](const dvbridge_measured_raw* raw, uint64_t tag, void* context)
          {
            auto* self = static_cast<CWinSystemGbmGLESContext*>(context);
            dvbridge_measured_picture picture;
            if (tag == self->m_dvMeasureEpoch &&
                dvbridge_measured_reduce(self->m_dvMeasured.get(), raw, &picture))
              dvbridge_measured_add(self->m_dvMeasured.get(), &picture);
          },
          this);
      dvbridge_measured_l1 l1{};
      measured.found = take == CDVHdr10PlusFill::Take::CUT
                           ? dvbridge_measured_take_cut(m_dvMeasured.get(), layer.pts, &l1)
                           : dvbridge_measured_take(m_dvMeasured.get(), layer.pts, &l1);
      measured.measured = l1.measured;
      measured.refresh = l1.refresh;
      measured.min = l1.min_pq;
      measured.max = l1.max_pq;
      measured.avg = l1.avg_pq;
    }
    // (the measurement failed to set up for this picture, the first one it was asked for: as above)
    if (!DVBRIDGE::Hdr10PlusFillFor(true, DVBRIDGE::MeasurementUnavailable()))
      return;
    unsigned int own[3] = {};
    const bool ownValid = Level1Of(metadata, own);
    out = m_dvFill.After(kind, own, ownValid, measured);
    m_dvFillLast = out;
    m_dvFillHaveLast = true;
    if (out.afterGap)
      CLog::Log(LOGINFO,
                "DVBridge: HDR10+ sent as Dolby Vision: {} pictures in a row without HDR10+ metadata "
                "in a scene of HDR10+, at {:.3f} s (credits that lose them, or a stream that leaves "
                "them out): its level 1 block is measured from the picture from the first of them on, "
                "once, and the display stays in Dolby Vision",
                CDVHdr10PlusFill::GAP_MAX, layer.pts / DVD_TIME_BASE);
    else if (out.measuredSceneStarts && !m_dvFillTold)
    {
      m_dvFillTold = true;
      CLog::Log(LOGINFO,
                "DVBridge: HDR10+ sent as Dolby Vision: the scene at {:.3f} s has {}: its level 1 "
                "block is measured from the picture, as for HDR10 measured as Dolby Vision, until "
                "a scene with HDR10+ statistics of its own; the display stays in Dolby Vision",
                layer.pts / DVD_TIME_BASE,
                (kind & CDVHdr10PlusFill::KIND) == CDVHdr10PlusFill::INCOMPLETE
                    ? "HDR10+ metadata without statistics of their own (no level 1 block can be "
                      "made of them)"
                    : "no HDR10+ metadata");
    }
    if (++m_dvFillFrames % 240 == 0)
      DVHdr10PlusFillTell("so far");
  }
  if (!out.apply || !metadata.Data())
    return;
  dvbridge_measured_l1 l1{};
  l1.measured = true;
  l1.refresh = out.refresh;
  l1.min_pq = out.min;
  l1.max_pq = out.max;
  l1.avg_pq = out.avg;
  std::vector<uint8_t> copy(metadata.Data(), metadata.Data() + metadata.Size());
  CDVMetadataBuffer made;
  if (dvbridge_measured_apply_level1(reinterpret_cast<AVDOVIMetadata*>(copy.data()), copy.size(),
                                     &l1) &&
      made.Assign(copy.data(), copy.size()))
    metadata = made;
}

bool CWinSystemGbmGLESContext::RenderDVBridge(const CDVBridgeGLES::Layer& layer,
                                            const AVFrame* enhancement,
                                            CDVMetadataBuffer metadata,
                                            dvbridge_geometry geometry,
                                            unsigned int serial,
                                            bool layerNotDecoded,
                                            bool measuredPicture,
                                            unsigned int hdr10Plus)
{
  m_dvFrame = false;
  m_dvRepeat = false;
  m_dvPrepared = {};
  m_tunnelSerial = 0;
  m_dvFramePts = layer.pts;
  m_dvStepFrame = {};
  m_dvGpuTimerFrame = -1;
  m_dvDrawnOver = false; // (Hades: nothing drawn over this frame's picture yet)
  m_dvFit = layer.fit;
  // Hades (3.0): the black of a film that Hades maps itself, as its own level 1 says it
  if (!hdr10Plus && !measuredPicture && NativeDVLowLatency())
  {
    const auto [dark, cut] = DarkestOf(metadata);
    FilmBlackSeen(DVBRIDGE::VideoNumber(), layer.pts, dark, cut);
  }
  // (Hades: not while native output is left for a display that lost the link: CNativeRelink)
  if (m_dvNativeRelink.Holds(SteadyNowNs() / 1000000, m_dispReset) || !BeginDVBridge())
  {
    m_dvShown = {};
    return false;
  }
  // Hades: HDR10 measured as Dolby Vision: the metadata of the picture as it is presented; and
  // HDR10+ sent as Dolby Vision, measured where its scene has no statistics of its own
  if (hdr10Plus)
    DVHdr10PlusMetadata(layer, metadata, hdr10Plus);
  else if (measuredPicture)
    DVMeasuredMetadata(layer, metadata);
  // A frame that a capture waits for (a screenshot, the thumbnail of a bookmark) is composed
  // like one with GUI elements, so that there is a picture to read (GetCaptureFramebuffer()).
  // (Hades: the video analyser reads the signal itself: SentPicture())
  const bool captured = FrameCaptured();
  const bool overlayFree = PictureAlone(captured);
  // Hades: GUI elements over the picture (not subtitles alone, nor a capture): the frames whose
  // pixels drawn over can be converted above level 0 (CDVGuiLevel)
  const bool guiElements =
      m_guiWillRender ? GetGUIElementCount() > 0 : (m_guiReusing && !m_guiFboClean);
  if (!overlayFree)
    m_dvGuiReuse.Frame(CDVGuiReuse::Classify(captured, guiElements), m_guiReusing);
  const bool guiFrame = guiElements && !captured;
  // What earlier sessions found with this GPU, driver and build, before the first frame; and the
  // automatic choices begin this output as its settings say (before the times of its frames are
  // taken, with the first of them: there are none to take then)
  DVPathRecall();
  DVLearnBegin();
  DVGpuTimerCollect();
  // Hades: the check of the bytes (video/dvverify): on for this native output, and the results
  // of the checks that are back
  const bool verifying = DVVerifyOn();
  DVVerifyCollect(0);
  // Hades: a picture whose enhancement picture was not decoded because the RPUs of the stream say
  // that the layer carries no residual (MEL) is a picture with a layer that is not drawn: as when
  // that layer was decoded, its way of drawing, step-down level and check are those of a frame
  // with a layer (layerWithoutResidual below), and the frame is the same to the bit. Its metadata
  // says so; one whose metadata does reconstruct a residual is a picture without its layer.
  bool layered = enhancement != nullptr || layerNotDecoded;
  // How a frame without GUI elements is drawn goes by its load, which its metadata tells before
  // it is drawn: all but whether its enhancement picture can be used, which is taken to be as
  // it was for the frame before.
  int l5[4];
  bool residual = false;
  uint64_t foreseen = 0;
  bool foresaw = CDVBridgeGLES::Foresee(metadata, layered, l5, residual);
  if (!enhancement && layered && (!foresaw || residual))
  {
    layered = false;
    foresaw = CDVBridgeGLES::Foresee(metadata, false, l5, residual);
  }
  if (foresaw)
    foreseen = CDVFrameLoad::Residual(m_dvPathLoad[layered].Take(layer.width, layer.height, l5[0],
                                                                 l5[1], l5[2], l5[3], residual),
                                      residual && !m_dvResidualLost);
  // Hades (3.0): a film made smaller for the shape of the user's screen is a load of its own (CNativeFit)
  foreseen = m_dvSmaller.Frame(GetGfxContext().GetScreenShape().smaller, layer.video,
                               layer.fit == SCREEN_SHAPE::NativeFit::SMALLER, foreseen, m_dvStep.Now()[layered]);
  // The video jumped (a seek, another stream): the frames around it say nothing of the levels
  if (const unsigned int seeks = m_dvStepSeeks.load(std::memory_order_relaxed);
      seeks != m_dvStepSeeksSeen)
  {
    m_dvStepSeeksSeen = seeks;
    for (auto& step : m_dvStep.Now())
      step.Seeked();
    m_dvGuiLevel.Seeked();
    m_dvGuiStep.Seeked();
    // (and a bar held for subtitles: armed again from the frame of the seek while they stay on,
    // told before this frame is drawn: issue #40, dvbridge_seeked())
    m_dvBridge->Seeked();
  }
  // The fidelity step-down level of this frame, by its format and by the levels that change
  // anything for it: the way of drawing it is chosen, and its time measured, with it
  const unsigned int foreseenLadder = m_dvBridge->StepLevels(CDVFrameLoad::WithResidual(foreseen));
  m_dvStepLevel = DVStepLevel(layered, foreseen, foreseenLadder);
  // Hades (V11): the upscaler of the video on the native bridge (NativeUpscaler()), for a picture drawn larger
  // than it is (its shaders run only then: KODI::UPSCALER::ShadersRun(), of the part of it that is shown). As
  // with the conversion (RenderDVConversion()), the upscaler goes first where the GPU cannot keep up, never the
  // fidelity of the picture: while it draws, the frames are drawn at level 0 (a level that the settings force
  // is kept), neither the step-down nor the levels of the frames with GUI elements time them (their GPU time
  // is the upscaler's, UpscaleStatsLog(): turned off where its pictures take 85 % of a refresh or more), and
  // those take them again once it is off
  const int upMethod = NativeUpscaler();
  const bool upView = dvbridge_geometry_has_view(&geometry);
  const bool upscaling =
      upMethod != 0 &&
      KODI::UPSCALER::ShadersRun(
          upMethod,
          upView ? geometry.view[2] - geometry.view[0] : static_cast<float>(geometry.source_width),
          upView ? geometry.view[3] - geometry.view[1] : static_cast<float>(geometry.source_height),
          static_cast<float>(geometry.width), static_cast<float>(geometry.height));
  if (upscaling && m_dvStepForced < 0 && m_dvStepAuto)
    m_dvStepLevel = 0;
  // Hades: a frame with GUI elements over the picture is drawn at the level that the frames with
  // GUI elements of its format were measured to need (CDVGuiStep), where Kodi chooses the
  // fidelity: the level of the frames without them (m_dvStepBase) wherever they keep up, and
  // always where nothing is over the picture
  m_dvStepBase = m_dvStepLevel;
  if (guiFrame && !upscaling && m_dvStepForced < 0 && m_dvStepAuto && foreseen != 0)
    m_dvStepLevel = m_dvGuiStep.Level(foreseen, m_dvStepBase, foreseenLadder, DVRefreshPeriodMs());
  m_dvBridge->SetStepLevel(m_dvStepLevel);
  // Hades: the pixels drawn over the picture of a frame with GUI elements are converted at the
  // level that the frames with GUI elements of its format and step-down level were measured to
  // need (CDVGuiLevel), where Kodi chooses the fidelity (the settings of the step-down); every
  // other frame at level 0, the conversion as it was. The bridge draws a level only for a picture
  // of profile 5 in the source transport, with its programs and its target made, else the highest
  // below it.
  m_dvBridge->SetGuiLevel(guiFrame && !upscaling && m_dvStepForced < 0 && m_dvStepAuto && foreseen != 0
                              ? m_dvGuiLevel.Level(foreseen, m_dvStepBase, DVRefreshPeriodMs())
                              : 0);
  // (as the setting gives it, or as measured for its load). Hades: a picture that goes out in the
  // source transport is drawn directly whenever nothing is over it (unless the
  // setting asks for the composed way): that way is the composition of its planes and their
  // packing, the other one all of that and the picture that Kodi draws over as well. It is not one
  // of the ways that are compared (a picture that is not at its own size goes out converted).
  // (Hades: or one that the bridge scales up in the composer's representation, which goes out in
  // that transport too: dvbridge_source_scale())
  const bool sourceWay =
      DVSourceWay(m_dvBridge->SourceTransportWanted(), m_dvBridge->LowLatency(),
                  // (3.0: or a part of it at its own size: a film moved into the shape of the user's screen)
                  dvbridge_render_own_size(geometry) || m_dvBridge->SourceScales(geometry));
  const bool direct = sourceWay ? m_dvEngine.path != CDVEngineSettings::Path::COMPOSED
                                : m_dvPath.Now()[layered].Direct(foreseen);
  // (the two ways of drawing its load are being compared: its time says nothing of its level)
  const bool comparing = !sourceWay && m_dvPath.Now()[layered].Comparing(foreseen);
  // Hades: the picture that is on the screen, drawn again the way it was drawn: kept there
  // (KeepDVBridgeFrame()). What decides the way (the load and the way of that load, above) does
  // not change when nothing has been drawn since.
  DVPicture frame;
  frame.valid = true;
  frame.serial = serial;
  frame.geometry = geometry;
  frame.layered = layered;
  frame.clean = overlayFree;
  frame.allowPacked = overlayFree && direct;
  frame.step = m_dvStepLevel;
  // Hades: an enhancement picture whose residual the metadata does not reconstruct (MEL, or NLQ
  // that changes nothing) is not imported. libplacebo leaves such a layer out before it draws
  // anything (pass_init()), so the frame is the same without it, to the bit.
  const bool layerWithoutResidual = layered && foresaw && !residual;
  // (the metadata gives the picture bars, which are written first where the picture fills the
  // raster: another kind of render, for the check)
  const bool bars = foresaw && (l5[0] > 0 || l5[1] > 0 || l5[2] > 0 || l5[3] > 0);
  const auto prepareStart = std::chrono::steady_clock::now();
  // Hades: what is not the preparation of the frame itself (the warm-up, the reference of a
  // check), left out of its time
  double extraMs = 0;
  // Hades: the GPU programs of the ways this native output can draw its frames, made ready with
  // its first frame (video/dvwarmup): the levels that the frames can be drawn at are the one that
  // is set (videoscreen.hadesdvstepmode, or advancedsettings.xml), else those that Kodi can step
  // down to where the setting lets it; and the direct way only where the way of drawing is not
  // set to always composed (videoscreen.hadesdvpathmode).
  if (!m_dvWarmed)
  {
    m_dvWarmed = true;
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
    if (!advanced || advanced->m_videoDVWarmup)
    {
      unsigned int levels = 1u << m_dvStepLevel;
      if (m_dvStepForced < 0 && m_dvStepAuto)
        levels |= m_dvBridge->StepLevels(CDVFrameLoad::WithResidual(foreseen));
      m_dvBridge->Warm(layer, layerWithoutResidual ? nullptr : enhancement, metadata, geometry,
                       levels, m_dvEngine.path != CDVEngineSettings::Path::COMPOSED,
                       DV_WARM_BUDGET_MS);
      extraMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                           prepareStart)
                     .count();
      m_dvExtraWork = true;
    }
  }
  // (Hades: but one that the video analyser measures in a pause is drawn again: what is on its way to the display is read)
  const bool keeps = DVKeepsPicture(frame);
  const bool analyserAsked = keeps && HADES_SCOPES::IsActive() && layer.stereo == 0;
  if (keeps && !(analyserAsked && HADES_SCOPES::Due()))
  {
    m_dvRepeat = true;
    // (as for a frame that draws it: what tells a picture that stands still)
    m_dvStill.Take(layer.pts,
                   std::chrono::duration<double, std::milli>(prepareStart.time_since_epoch()).count());
    // Hades: the check of a refresh that keeps the picture on the screen: the picture that would
    // be drawn now, against the transport that was copied when it was presented. Nothing else is
    // drawn in this refresh.
    if (verifying)
    {
      const bool shownResidual = m_dvBridge->GetPresentedDetail().fel;
      // (Hades: and in the transport it went out in)
      const bool shownSource = m_dvBridge->GetPresentedDetail().transport == 0;
      if (DVVerifyTake(true, true, m_dvVerifyShownDirect, shownResidual, bars, layer.pts,
                       shownSource))
      {
        // (a picture shown without the residual that its reference has: its layer could not be
        // imported then; another picture, not a fault)
        if (m_dvBridge->VerifyDraw(layer, enhancement, metadata, geometry, m_dvVerifyShownDirect) &&
            m_dvBridge->VerifyResidual() == shownResidual &&
            m_dvBridge->VerifyCompare(m_dvVerifyFrame.number))
        {
          DVVerifyCompared(m_dvVerifyFrame);
          m_dvExtraWork = true;
        }
        else
          m_dvVerify.Missed();
      }
    }
    return true;
  }
  DVRepeatDrawn(frame);
  // Hades: the check of this frame: its reference is drawn now, before the time of the frame's
  // own GPU work is taken, the way the frame is going to be drawn; its transport is compared once
  // it is packed (PresentRender())
  m_dvVerifyPending = false;
  if (verifying)
  {
    const bool tries = frame.allowPacked && m_dvBridge->TriesDirect(geometry);
    if (DVVerifyTake(false, overlayFree, tries, CDVFrameLoad::WithResidual(foreseen), bars,
                     layer.pts, sourceWay))
    {
      const auto verifyStart = std::chrono::steady_clock::now();
      m_dvVerifyPending = m_dvBridge->VerifyDraw(layer, enhancement, metadata, geometry, tries);
      extraMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                           verifyStart)
                     .count();
      if (!m_dvVerifyPending)
        m_dvVerify.Missed();
    }
  }
  // Hades: the video analyser, while it is open, on Low-Latency (which Hades maps to the display): this
  // picture as composed, and as the settings saved map it where the picture profile changed them
  // (ScopesAside()), drawn aside before the time of the frame's own GPU work is taken, as the reference of
  // a check is
  if (HADES_SCOPES::IsActive() && m_dvBridge->LowLatency() && layer.stereo == 0)
  {
    const auto asideStart = std::chrono::steady_clock::now();
    float shown[4];
    dvbridge_geometry_view(&geometry, shown);
    dvbridge_view view{};
    view.src_x0 = shown[0];
    view.src_y0 = shown[1];
    view.src_x1 = shown[2];
    view.src_y1 = shown[3];
    view.dst_width = geometry.width;
    view.dst_height = geometry.height;
    if (ScopesAside(*m_dvBridge, layer, layerWithoutResidual ? nullptr : enhancement, &metadata, nullptr,
                    view, m_dvLowLatencyMapping, m_dvLowLatencyWithout, true, analyserAsked))
    {
      extraMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                           asideStart)
                     .count();
      m_dvExtraWork = true;
    }
  }
  // Hades: what will be drawn over the picture of a frame that is composed: the GUI, which
  // CompositeGui() composites from its FBO, whose content is final by now (the GUI pass, text
  // subtitles among it, comes before the video's). The composed way of the source transport then
  // makes the picture that it is drawn over only where the GUI reaches (the same bytes). PQ
  // subtitles, drawn into the picture after this, and a capture, which reads it, make it whole
  // first (BeginDVBridgeHDROverlays(), GetCaptureFramebuffer()); a frame that a capture waits for
  // is made whole from the start. To measure on hardware what it saves, advancedsettings.xml can
  // turn it off: <video><dvdrawntiles>false</dvdrawntiles></video>
  const auto drawnSettings = CServiceBroker::GetSettingsComponent();
  const bool drawnTiles =
      !drawnSettings || drawnSettings->GetAdvancedSettings()->m_videoDVDrawnTiles;
  // Hades: and the packer composites the GUI itself, from its texture, with the arithmetic of the
  // composite, for a frame presented a frame ahead (whose level 5 block takes every edge with bars:
  // nothing of the picture with the GUI over it is measured), where the composite converts into PQ
  // in full range: then the picture of 3840x2160 32-bit floats that the GUI was composited into, the
  // composite's read and write of it and the packer's read are not made (the same bytes wherever the
  // GUI covers nothing). Weak GPUs are those that present a frame ahead. advancedsettings.xml:
  // <video><dvguiinplace>false</dvguiinplace></video>
  // (Hades: only where the composite converts exactly, KODI_GUI_EXACT: one with the LUTs of a GPU
  // without highp in fragment shaders draws other colours, which the packer does not reproduce)
  // Hades: and with Low-Latency, for every frame: it sends no metadata, so there is no level 5
  // block to measure, and the packer of the converted transport composites the GUI as it packs
  // where it has the program for it (CDVBridgeGLES::SetDrawnOver(),
  // dvbridge_gl_pack_no_metadata_gui()): the composite's read and write of the 3840x2160 picture
  // of 32-bit floats under the GUI, and the clear of that picture where the GUI was over the bars
  // of a picture that does not fill the raster, are not made. Measured on the software bridge with
  // Kodi's composite: the same bytes with a GUI over 10, 40 and 100 % of the screen (idea:
  // CroqueMr's CB1, #197)
  // Hades: and with standard Dolby Vision, in every frame that goes out converted, presented a frame
  // ahead or not, the packer of the converted transport composites the GUI as it packs the frame with
  // its metadata, where it has the program for it (CDVBridgeGLES::SetDrawnOver(),
  // dvbridge_gl_pack_gui()); the level 5 block of a frame that measures what is drawn over the bars
  // measures it from the GUI texture, as from the picture with the GUI composited into it
  // (dvbridge_source_cover_gui()). The same bytes wherever the GUI covers nothing.
  // Hades (3.0.1): and so in the source transport, in every frame: the player information left open cost
  // as much again as the film (the picture of 32-bit floats made under it, the GUI composited into it and
  // read back, at every picture). The same bytes, under the GUI too, on the software bridge.
  float guiInPlace = 0.0f;
  float guiInPlaceStandard = 0.0f;
  if (!overlayFree && !captured && drawnTiles && m_guiFbo.IsValid() && m_compositeShader &&
      m_compositeShader->IsPQ() && !m_compositeCodeBits &&
      (!drawnSettings || drawnSettings->GetAdvancedSettings()->m_videoDVGuiInPlace))
  {
    // (where what the GUI draws over the bars cannot be measured from its texture, only in the frames
    // presented a frame ahead, whose level 5 block takes the box of what is drawn: not in the frame
    // that makes a held change of mode, which waits)
    const bool sourceInPlace =
        m_dvBridge->LowLatency() || m_dvBridge->CanCoverInPlace() ||
        (DVAheadWanted() &&
         m_modeAnnounce.Pending() != CHeldModeAnnouncement::Step::BEFORE_NEXT);
    if (m_compositeShader->IsExact())
    {
      guiInPlace = sourceInPlace ? m_compositeShader->GetPQPeak() : 0.0f;
      guiInPlaceStandard = !m_dvBridge->LowLatency() ? m_compositeShader->GetPQPeak() : 0.0f;
    }
    else if (!m_dvGuiInPlaceNotExactSaid)
    {
      m_dvGuiInPlaceNotExactSaid = true;
      CLog::Log(LOGINFO, "DVBridge: the GUI over the picture is composited by Kodi, not by the packer "
                         "of the transport: the GUI composite of this GPU converts with its tables (no "
                         "highp in fragment shaders), which the packer does not reproduce "
                         "(video/dvguiinplace)");
    }
  }
  // (Hades: with the composite's tone curve, which the packer draws the same way)
  if (!overlayFree && !captured && drawnTiles && m_guiFbo.IsValid())
    m_dvBridge->SetDrawnOver(m_guiFbo.Texture(), m_guiFboWidth, m_guiFboHeight,
                             m_compositeShader ? m_compositeRevision : 0, guiInPlace,
                             m_compositeShader ? m_compositeShader->GetGamma() : 0.0f,
                             guiInPlaceStandard);
  else
    m_dvBridge->SetDrawnOver(0, 0, 0);
  DVGpuTimerMark(true);
  // Hades: the 3D LUT of the display (DisplayLut.h): Low-Latency, which the bridge maps to the display, takes the
  // display's LUT for HDR; native Dolby Vision that the TV maps takes none (the bridge never applies one to it)
  m_dvBridge->SetLuts(LutFor(m_dvBridge->LowLatency() ? DISPLAY_LUT::Output::DV_LOW_LATENCY
                                                      : DISPLAY_LUT::Output::DV_TV_LED,
                             DISPLAY_LUT::GAMUT_BT709, layer.video),
                      LutHalf());
  // (Hades: a layer without residual is set aside by the bridge, which tells the log of it)
  m_dvFrame = m_dvBridge->PrepareHardware(layer, enhancement, metadata, geometry,
                                          overlayFree && direct, layerWithoutResidual,
                                          !enhancement && layered);
  LutDrawn(m_dvFrame, m_dvBridge->LutApplied(), m_dvBridge->LutFailed());
  // Hades (V11): the upscaler's shaders did not draw this picture as they should (the bridge drew it without
  // them, and draws the rest without them): turned off for the video
  if (upscaling && m_dvBridge->UpscalerUncomposed())
    DisableUpscaler("the composer of ETSI GS CCM 001 did not compose a picture of this Dolby Vision "
                    "video, so its shaders would have read the luma of the base layer");
  else if (upscaling && m_dvBridge->UpscalerFailed())
    DisableUpscaler("libplacebo could not draw its shaders on this GPU");
  if (upscaling)
  {
    ++(m_dvFrame ? m_upscaleStats.mapped : m_upscaleStats.notMapped);
    UpscaleStatsLog(false);
  }
  // (a frame drawn another way than its reference, or without the residual that its reference
  // has: nothing to compare it with)
  if (m_dvVerifyPending &&
      (!m_dvFrame || m_dvBridge->Direct() != m_dvVerifyFrame.direct ||
       m_dvBridge->PreparedResidual() != m_dvBridge->VerifyResidual()))
  {
    m_dvVerifyPending = false;
    m_dvVerify.Missed();
  }
  if (m_dvFrame && overlayFree)
    m_dvPlainDirect = m_dvBridge->Direct() ? 1 : 0;
  // Hades: the tile mask of what the GUI can reach, for the composite of the frames whose GUI
  // pass is left out: asked for where this frame has the GUI composited over it, in the source
  // transport
  DVTilesUpdate(m_dvFrame && m_guiReusing && !overlayFree && !captured && drawnTiles &&
                guiInPlace <= 0.0f && drawnSettings &&
                drawnSettings->GetAdvancedSettings()->m_videoDVGuiScissor);
  if (m_dvFrame)
  {
    frame.tooSmall = upMethod != 0 && !upscaling;
    frame.upscaler = upscaling && m_dvBridge->Upscaled() ? upMethod : 0;
    m_dvPrepared = frame;
  }
  else
    m_dvShown = {};
  // The load it turned out to be of: the same frame, with or without its residual.
  uint64_t load = 0;
  if (m_dvFrame && foreseen != 0)
  {
    load = CDVFrameLoad::Residual(foreseen, m_dvBridge->PreparedResidual());
    if (residual)
      m_dvResidualLost = !m_dvBridge->PreparedResidual();
  }
  // A picture that stands still (the video is paused, or waits for data) is drawn like any
  // other, and not measured: nothing is decoded meanwhile, and it does not cost what a frame
  // costs while the video plays.
  const bool still = m_dvStill.Take(
      layer.pts,
      std::chrono::duration<double, std::milli>(prepareStart.time_since_epoch()).count());
  // Hades: level 5 offsets that say bars where the picture has content: a few pictures measured (not
  // one that stands still, nor one whose metadata are made here: HDR10 measured, HDR10+ sent as it)
  DVCheckL5(layer, metadata, still || measuredPicture || hdr10Plus != 0);
  // (Hades: nor one drawn with the upscaler, above)
  const bool measured = overlayFree && !still && !upscaling;
  // Hades: a frame with something drawn over it that took the picture of its frame before as
  // that one made it (CDVBridgeGLES::Reused(): a pause with the OSD over it, a picture shown for
  // another refresh) costs less than a picture: like one that stands still, it is not measured,
  // neither for the levels of the frames with GUI elements nor for presenting a frame ahead
  const bool reused = m_dvFrame && m_dvBridge->Reused();
  // (Hades: and one of the two ways that the choice of the way compares)
  const bool pathMeasured = measured && !sourceWay;
  if (overlayFree && still)
    m_dvStats.still++;
  // Hades: a frame that the bridge drew, not a picture that stands still, for the power profile of
  // the GPU (GPUPOWER)
  if (m_dvFrame && !still && m_gpuPower)
    m_gpuPower->Drawn(GPUPOWER::Drawing::NATIVE);
  // A frame that is not of the load it was asked for with, or that was not drawn, counts for
  // the comparison of that load: it does not wait for frames that do not come.
  if (pathMeasured && foreseen != 0 && load != foreseen)
    DVPathReport(m_dvPath.Now()[layered].Missed(foreseen), layered, foreseen, DVRefreshPeriodMs());
  if (m_dvFrame)
  {
    // Hades: the levels that change anything for it as it was drawn, in the transport it went out
    // in (the level was chosen with those of the frame before: a frame of another transport counts
    // for its own, CDVStepDown::Measured())
    const unsigned int ladder = m_dvBridge->StepLevels(CDVFrameLoad::WithResidual(load));
    // Hades: a frame with GUI elements whose picture the bridge can draw above level 0 (as it was
    // drawn: profile 5 in the source transport; or a picture in YCbCr without an enhancement
    // residual, whose level 1 sends such frames converted), while the video plays, is one that the
    // decision of the level of the conversion under the GUI takes (CDVGuiLevel)
    const int guiTop = m_dvBridge->GuiTop();
    const bool guiMeasured = guiFrame && !still && !reused && !upscaling && guiTop > 0;
    // Hades: ... and one whose ladder, as it was drawn, has a level below that of the frames without
    // GUI elements of its format, of the step-down level of the frames with GUI elements
    // (CDVGuiStep; not one that CDVGuiLevel measures: the two never share a frame)
    const bool guiStepMeasured =
        guiFrame && !still && !reused && !upscaling && !guiMeasured && CDVGuiStep::Applies(m_dvStepBase, ladder);
    if (guiFrame && still)
      m_dvGuiStep.Interrupted();
    DVFilmFrame(!still && !reused, overlayFree);
    DVGpuTimerTag(measured, pathMeasured, direct, m_dvBridge->Direct(), layered, load,
                  !still && !reused, comparing, ladder, guiMeasured, guiTop,
                  m_dvBridge->GuiConverts(), !guiElements && !still, guiStepMeasured,
                  upscaling && m_dvFrame);
    // what its presentation is told with (DVStepPresented())
    m_dvStepFrame.valid = true;
    m_dvStepFrame.layered = layered;
    m_dvStepFrame.format = load;
    m_dvStepFrame.level = m_dvStepLevel;
    m_dvStepFrame.ladder = ladder;
    // Hades: (not when work that is not the frame's own went to the GPU before it: when it is
    // presented says nothing of whether the frames keep up)
    m_dvStepFrame.measured = measured && !m_dvExtraWork && !m_dvVerifyPending;
    m_dvStepFrame.gui = guiMeasured && !m_dvExtraWork && !m_dvVerifyPending;
    m_dvStepFrame.base = m_dvStepBase;
    m_dvStepFrame.guiStep = guiStepMeasured && !m_dvExtraWork && !m_dvVerifyPending;
  }
  m_dvExtraWork = false;
  const double prepareMs = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - prepareStart).count() -
                           extraMs;
  m_dvStats.prepared++;
  m_dvStats.prepareSumMs += prepareMs;
  m_dvStats.prepareMaxMs = std::max(m_dvStats.prepareMaxMs, prepareMs);
  if (!overlayFree)
    m_dvStats.withGui++;
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  return m_dvFrame;
}

bool CWinSystemGbmGLESContext::BeginDVBridgeHDROverlays()
{
  // Kodi draws PQ bitmap subtitles (overlays with m_isHDROverlay, e.g. the PGS of a PQ stream)
  // onto the window framebuffer right after the video, outside the GUI pass. With native DV
  // output PresentRender() packs the PQ picture into that framebuffer and overwrites whatever
  // was drawn there, so the subtitles never reached the TV. Draw them into the PQ picture
  // instead: after the video and before CompositeGui(), the same order as the ordinary HDR
  // path, so the OSD still covers them. The palette is already PQ (the destination counts as
  // PQ while the GUI is composited), as is the picture.
  if (!m_outputHandover.HoldsOutput() || !m_dvFrame || !m_dvBridge || !m_dvBridge->Composable())
    return false;
  // Hades: the subtitles may go anywhere over the picture, which may have been made where the GUI
  // reaches only (RenderDVBridge(), SetDrawnOver()): made whole first
  if (!m_dvBridge->CompletePicture())
    return false;
  HADES_SCOPES::DrawnOver();
  const auto target = m_dvBridge->GetPQFramebuffer();
  if (!target)
    return false;
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &m_dvOverlayFramebuffer);
  glGetIntegerv(GL_VIEWPORT, m_dvOverlayViewport);
  m_dvOverlayScissor = glIsEnabled(GL_SCISSOR_TEST);
  glBindFramebuffer(GL_FRAMEBUFFER, target);
  // Hades: subtitles may go over the bars: they are cleared again before the next picture
  m_dvBridge->PQTextureDrawn();
  // (Hades: and they are drawn over the picture: see PresentRender())
  m_dvDrawnOver = true;
  glViewport(0, 0, m_dvRaster.width, m_dvRaster.height);
  glDisable(GL_SCISSOR_TEST);
  // The PQ texture stores the logical top at row zero (see CompositeGui()): flip the clip-space
  // Y of the current projection, leaving the screen coordinates of the overlays unchanged.
  glMatrixProject.Push();
  CMatrixGL flipped{1, 0, 0, 0, 0, -1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  flipped.MultMatrixf(glMatrixProject.Get());
  glMatrixProject.Get() = flipped;
  glMatrixProject.Load();
  return true;
}

void CWinSystemGbmGLESContext::EndDVBridgeHDROverlays(
    const std::optional<std::array<float, 4>>& drawn)
{
  // Hades: where in the raster they went, for the level 5 block of a frame ahead (DVCoverBox()): the
  // screen coordinates of the overlays are taken over the whole raster (BeginDVBridgeHDROverlays()),
  // and two pixels more on each side hold what their bilinear sample reaches
  const float sw = static_cast<float>(GetGfxContext().GetWidth());
  const float sh = static_cast<float>(GetGfxContext().GetHeight());
  if (drawn && sw > 0.0f && sh > 0.0f)
  {
    const float sx = m_dvRaster.width / sw, sy = m_dvRaster.height / sh;
    const auto at = [](float v, int lo, int hi) { return std::clamp(static_cast<int>(v), lo, hi); };
    m_dvOverlayBox = {at(std::floor((*drawn)[0] * sx) - 2, 0, m_dvRaster.width),
                      at(std::floor((*drawn)[1] * sy) - 2, 0, m_dvRaster.height),
                      at(std::ceil((*drawn)[2] * sx) + 2, 0, m_dvRaster.width),
                      at(std::ceil((*drawn)[3] * sy) + 2, 0, m_dvRaster.height)};
    m_dvOverlaysOver = true;
  }
  else if (!drawn)
    m_dvOverlaysEmpty = true;
  else
  {
    m_dvOverlayBox = {0, 0, m_dvRaster.width, m_dvRaster.height};
    m_dvOverlaysOver = true;
  }
  glMatrixProject.PopLoad();
  glBindFramebuffer(GL_FRAMEBUFFER, m_dvOverlayFramebuffer);
  glViewport(m_dvOverlayViewport[0], m_dvOverlayViewport[1], m_dvOverlayViewport[2],
             m_dvOverlayViewport[3]);
  if (m_dvOverlayScissor)
    glEnable(GL_SCISSOR_TEST);
}

void CWinSystemGbmGLESContext::SetDVBridgeSubtitles(const std::optional<std::array<float, 4>>& drawn,
                                                    unsigned int stream)
{
  // Hades: in the raster as the overlays are taken (EndDVBridgeHDROverlays()), two pixels more on
  // each side for the bilinear sample
  if (!m_dvFrame || !m_dvBridge)
    return;
  const float sw = static_cast<float>(GetGfxContext().GetWidth());
  const float sh = static_cast<float>(GetGfxContext().GetHeight());
  if (!drawn || sw <= 0.0f || sh <= 0.0f)
  {
    m_dvBridge->SetSubtitles(nullptr, stream);
    return;
  }
  const float sx = m_dvRaster.width / sw, sy = m_dvRaster.height / sh;
  const auto at = [](float v, int lo, int hi) { return std::clamp(static_cast<int>(v), lo, hi); };
  const std::array<int, 4> box{at(std::floor((*drawn)[0] * sx) - 2, 0, m_dvRaster.width),
                               at(std::floor((*drawn)[1] * sy) - 2, 0, m_dvRaster.height),
                               at(std::ceil((*drawn)[2] * sx) + 2, 0, m_dvRaster.width),
                               at(std::ceil((*drawn)[3] * sy) + 2, 0, m_dvRaster.height)};
  m_dvBridge->SetSubtitles(box.data(), stream);
}

bool CWinSystemGbmGLESContext::EndDVBridgeAfterVideo()
{
  // Hades: the output goes back to the menus in Dolby Vision, where they go on (CDVMenus::AfterVideo())
  if (m_outputHandover.HoldsOutput() && DVMenusAfterVideo())
    return true;
  if (m_outputHandover.HoldsOutput() && DVEndWaitsForMode(m_outputHandover))
  {
    m_dvEndDeferredUntil = std::chrono::steady_clock::now() + DV_END_WAIT;
    m_dvEndDeferred = true;
    CLog::Log(LOGINFO,
              "DVBridge: the video ended; the ordinary output comes back with the change of mode "
              "that follows, in one commit (within {} ms)",
              DV_END_WAIT.count());
    return true;
  }
  return EndDVBridge();
}

namespace
{
// Hades: the change of mode that VideoPlayer makes for a video that opens (DVBRIDGE::OpenedOutput,
// 0 none), and its resolution
std::atomic<int> g_modeChangeOutput{0};
std::atomic<int> g_modeChangeResolution{-1};
// ... and whether its stream has more than 8 bits per component (the depth of the link)
std::atomic<bool> g_modeChangeDeep{false};
// ... and whether it is a 3D video whose HDR goes out as SDR (DVBRIDGE::Stereo3DAsSdrOf())
std::atomic<bool> g_modeChangeStereoAsSdr{false};

int64_t NowMs()
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
} // namespace

void DVBRIDGE::ModeChangeForVideo(OpenedOutput output, int resolution, bool deep, bool stereoAsSdr)
{
  g_modeChangeResolution = resolution;
  g_modeChangeDeep = deep;
  g_modeChangeStereoAsSdr = stereoAsSdr;
  g_modeChangeOutput = static_cast<int>(output);
}

void DVBRIDGE::ModeChangeForVideoDone()
{
  g_modeChangeOutput = 0;
  g_modeChangeResolution = -1;
  g_modeChangeDeep = false;
  g_modeChangeStereoAsSdr = false;
}

namespace
{
// Hades: the change of mode that VideoPlayer told of (its DVBRIDGE::OpenedOutput), where res is
// that one and no other one that came meanwhile; 0 otherwise
int OutputToldFor(const RESOLUTION_INFO& res)
{
  const int output = g_modeChangeOutput;
  const int told = g_modeChangeResolution;
  if (output == 0 || told < 0)
    return 0;
  const RESOLUTION_INFO& asked =
      CDisplaySettings::GetInstance().GetResolutionInfo(static_cast<RESOLUTION>(told));
  if (asked.strId != res.strId || asked.iScreenWidth != res.iScreenWidth ||
      asked.iScreenHeight != res.iScreenHeight || asked.dwFlags != res.dwFlags)
    return 0;
  return output;
}
} // namespace

bool CWinSystemGbmGLESContext::SetStereoModeInPlace(RESOLUTION_INFO& res)
{
  // Hades: not while native Dolby Vision has the output, nor while something waits for the next
  // change of mode (SetFullScreen(): the restoration after a video, a move into another mode, the
  // output set up with the Dolby Vision signal, the menus in Dolby Vision, a change of mode that
  // VideoPlayer told of), nor while the output is off after flips that stalled
  if (m_outputHandover.HoldsOutput() || m_dvEndDeferred || m_dvMovePending || m_dvHandOver ||
      m_dvStartWaits || m_dvMenus || g_modeChangeOutput != 0 || m_flipOutputOff ||
      !CWinSystemGbm::SetStereoModeInPlace(res))
    return false;
  // As after a change of mode: the conversion of the pictures begins again (the eyes drawn another
  // way cost the GPU another time: its step-down measures again), and the renderer is set up for
  // the window
  EndDVConversion();
  CRenderSystemGLES::ResetRenderSystem(res.iWidth, res.iHeight);
  return true;
}

LinkContent CWinSystemGbmGLESContext::LinkContentOfMode(const RESOLUTION_INFO& res)
{
  // The video that opens, by what its stream says before its decoder is open: its HDR goes out
  // only where Kodi's HDR output sends it (SetHDR()), as HoldsModeForVideo() reads it
  const int output = OutputToldFor(res);
  if (output == 0)
    return CWinSystemGbm::LinkContentOfMode(res);
  // (Hades, issue #33: not a 3D video whose HDR goes out as SDR by the choice for 3D video, which is
  // told as HDR for its hold, HoldsModeForVideo(): a change of mode that was not held set an HDR mode
  // at 12 bits for it, and the SDR one with its output)
  const bool hdr = output == static_cast<int>(DVBRIDGE::OpenedOutput::HDR) &&
                   !g_modeChangeStereoAsSdr && IsHDRDisplaySettingEnabled() && IsHDRDisplay();
  return LinkContentOfVideo(output == static_cast<int>(DVBRIDGE::OpenedOutput::NATIVE_DV), hdr,
                            g_modeChangeDeep);
}

bool CWinSystemGbmGLESContext::OutputMoveBlocked() const
{
  return CWinSystemGbm::OutputMoveBlocked() || m_dvEndDeferred || m_dvMovePending ||
         m_dvHandOver || m_dvStartWaits || g_modeChangeOutput != 0 || m_guiCompositing ||
         m_flipOutputOff;
}

bool CWinSystemGbmGLESContext::LinkAgainBusy() const
{
  // (a change of mode held for the video that opens, and what native output waits with on its way in
  // or out: none of it is cut in two)
  return m_modeHold.Holding() != CModeChangeHold::Kind::NONE || m_dvEndDeferred ||
         m_dvMovePending || m_dvHandOver || m_dvStartWaits || g_modeChangeOutput != 0 ||
         m_dvNativeRelink.Holds(NowMs(), m_dispReset) ||
         (m_outputHandover.HoldsOutput() && !m_dvRendererNative && !m_dvMenus);
}

bool CWinSystemGbmGLESContext::HoldsModeForVideo(const RESOLUTION_INFO& res)
{
  // The change that VideoPlayer told of, and no other one that came meanwhile
  const int output = OutputToldFor(res);
  if (output == 0)
    return false;
  using Video = CModeChangeHold::Video;
  Video video = output == static_cast<int>(DVBRIDGE::OpenedOutput::NATIVE_DV) ? Video::NATIVE_DV
                : output == static_cast<int>(DVBRIDGE::OpenedOutput::HDR)     ? Video::HDR
                                                                               : Video::ORDINARY;
  // HDR signalling goes out only where Kodi's HDR output sends it (SetHDR()): elsewhere the video
  // sets up nothing after its mode, which is its only change
  if (video == Video::HDR && !(IsHDRDisplaySettingEnabled() && IsHDRDisplay()))
    video = Video::ORDINARY;
  return CModeChangeHold::StartHolds(video, ModeChangeOf(res));
}

bool CWinSystemGbmGLESContext::SetResolutionInPlace(RESOLUTION_INFO& res)
{
  if (!CWinSystemGbm::SetResolutionInPlace(res))
    return false;
#ifdef HAVE_DVBRIDGE
  // (as after a change of mode, SetFullScreen(): the conversion of the pictures begins again for
  // what comes next)
  EndDVConversion();
#endif
  CRenderSystemGLES::ResetRenderSystem(res.iWidth, res.iHeight);
  return true;
}

void CWinSystemGbmGLESContext::AddResolutionInPlaceFacts(const RESOLUTION_INFO& res,
                                                         RESOLUTION_IN_PLACE::Facts& facts)
{
  // (the output turned off after flips that did not come is turned on by a change of mode)
  facts.outputOff = facts.outputOff || m_flipOutputOff;
#ifdef HAVE_DVBRIDGE
  // Native Dolby Vision that waits for the next change of mode (SetFullScreen(): its end, its move
  // into the mode of the next video, its start signal, its menus) or holds the output; and a video
  // that opens in it, whose signal or hold goes with the change of mode (DVStartSignal(),
  // HoldsModeForVideo())
  facts.nativeDV = facts.nativeDV || m_dvEndDeferred || m_dvMovePending || m_dvHandOver ||
                   m_dvStartWaits || m_dvMenus || m_outputHandover.HoldsOutput();
  facts.nativeDVOpens = OutputToldFor(res) == static_cast<int>(DVBRIDGE::OpenedOutput::NATIVE_DV);
#endif
}

bool CWinSystemGbmGLESContext::DVStartSignal(const RESOLUTION_INFO& res)
{
  // Only the change that VideoPlayer told of for a video that goes out natively, and only where
  // nothing is in doubt (CDVStartSignal::Refuses()); else the change is held, as before
  if (OutputToldFor(res) != static_cast<int>(DVBRIDGE::OpenedOutput::NATIVE_DV))
    return false;
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
  CDVStartSignal::Change change;
  change.switchedOn = !advanced || advanced->m_videoDVStartSignal;
  change.nativeOpens = true;
  change.holds =
      CModeChangeHold::StartHolds(CModeChangeHold::Video::NATIVE_DV, ModeChangeOf(res));
  change.transportMode = DVTransportModeOf(res);
  change.standard = !NativeDVLowLatency() && !NativeDVHdmi14b();
  change.disabled = NativeDVOutputDisabled();
  change.videoOutput = m_videoOutputUp;
  change.profile = g_dvStreamProfile;
  change.compatibility = g_dvStreamCompatibility;
  change.busy = m_modeHold.Holding() != CModeChangeHold::Kind::NONE ||
                m_outputHandover.HoldsOutput() || m_dvEndDeferred || m_dvMovePending ||
                m_dvHandOver || m_dvStartWaits || m_guiCompositing;
  // (Hades: the window is of the size that native output has in that mode)
  const DVBRIDGE::RasterSize raster =
      DVBRIDGE::RasterOfWindow(res.iScreenWidth, res.iScreenHeight, DVRasters());
  change.windowFits = m_nWidth == raster.width && m_nHeight == raster.height &&
                      GetOutputBitDepth() == 8 && m_renderableType == EGL_OPENGL_ES3_BIT;
  if (const auto refusal = m_dvStart.Refuses(change); refusal != CDVStartSignal::Refusal::NONE)
  {
    CLog::Log(LOGINFO,
              "DVBridge: the Dolby Vision signal is not set up with the change of mode to {}x{} @ "
              "{:.3f} Hz ({}): it goes out with the first frame of the video, as before",
              res.iScreenWidth, res.iScreenHeight, res.fRefreshRate, CDVStartSignal::Why(refusal));
    return false;
  }
  const auto started = std::chrono::steady_clock::now();
  // (the output is being set up: the outputs are not looked at for a while)
  VideoSeen();
  // Native output begins in the mode on the screen, nothing committed: what it captures to put
  // back is what the screen has (BeginDVBridge() says in the log why where it cannot)
  if (!BeginDVBridge())
  {
    DVStartRelease();
    m_dvStart.Refused();
    CLog::Log(LOGWARNING, "DVBridge: the Dolby Vision signal could not be set up with the change of "
                          "mode (native output could not begin): the change of mode waits for the "
                          "first frame of the video, as before; not tried so again until Kodi is "
                          "started again");
    return false;
  }
  unsigned int packets = 0;
  const char* why = nullptr;
  if (!m_dvBridge->DrawStartSignal(0, m_nWidth, m_nHeight, true, packets, why))
  {
    m_dvBridge->StartSignalPresented(false);
    DVStartRelease();
    m_dvStart.Refused();
    CLog::Log(LOGWARNING,
              "DVBridge: the frame that sets the Dolby Vision signal up could not be drawn ({}): the "
              "change of mode waits for the first frame of the video, as before; not tried so "
              "again until Kodi is started again",
              why ? why : "no reason given");
    return false;
  }
  // The mode of the video, selected as a change that is held is (HoldModeChange()): the commit of
  // the frame carries it, with the transport, as the first frame of the video would have
  if (!m_DRM->SetMode(res))
  {
    m_dvBridge->StartSignalPresented(false);
    DVStartRelease();
    m_dvStart.Refused();
    CLog::Log(LOGWARNING, "DVBridge: the mode of the video could not be selected for the Dolby "
                          "Vision signal: the change of mode is made as before");
    return false;
  }
  m_DRM->SetVideoMode(res, nullptr);
  // The change of mode is told with the commit that makes it (CHeldModeAnnouncement): this frame's,
  // or, where it does not go out, the restoration's below
  m_modeAnnounce.Held();
  // (its GPU work finished, as for a frame of native output presented the way that waits)
  glFinish();
  bool presented = false;
  const char* failed = "its buffer could not be swapped";
  if (SwapOutputBuffers())
  {
    // Told as the change of mode that it makes: lost now, back once the delay that the user set has
    // passed after it (SendDisplayReset()), as every other change of the refresh rate is
    AnnounceHeldModeChange(true);
    presented = FlipDVBridgePage(m_outputHandover, false);
    HeldModeChangeCommitted(presented, true);
    failed = "its buffer could not be presented";
  }
  m_dvBridge->StartSignalPresented(presented);
  const auto sent = std::chrono::steady_clock::now();
  const double ms = std::chrono::duration<double, std::milli>(sent - started).count();
  if (!presented)
  {
    // Fail closed: the ordinary output, with the mode of the video in its commit (as after a first
    // frame of native output that the driver refused); the video begins native output with its
    // first frame, as before. A restoration that is refused too is made again (PresentRender()).
    m_dvStart.Refused();
    CLog::Log(LOGWARNING,
              "DVBridge: the change of mode to {}x{} @ {:.3f} Hz with the Dolby Vision signal set "
              "up for the video did not go out ({}, {:.0f} ms): the ordinary output is restored "
              "with the mode, and the video begins native output with its first frame, as before; "
              "not tried so again until Kodi is started again",
              res.iScreenWidth, res.iScreenHeight, res.fRefreshRate, failed, ms);
    if (!EndDVBridge())
      m_dvRestoreRetry = std::chrono::steady_clock::now();
    return true;
  }
  m_dvStart.Sent(NowMs());
  m_dvStartWaits = true;
  m_dvStartRefreshAsked = false;
  m_dvStartAt = sent;
  m_dvStartFirstFrame = true;
  m_dvStartReset = true;
  CLog::Log(LOGINFO,
            "DVBridge: the change of mode to {}x{} @ {:.3f} Hz went out with the Dolby Vision "
            "signal set up for the video that opens, before its first picture: a transport frame "
            "of black with {} metadata packet{}, in one commit, {:.0f} ms after the change was "
            "asked for; the video takes it with its first frame (within {} ms; "
            "video/dvstartsignal)",
            res.iScreenWidth, res.iScreenHeight, res.fRefreshRate, packets, packets == 1 ? "" : "s",
            ms, CDVStartSignal::WAIT_MS);
  return true;
}

void CWinSystemGbmGLESContext::DVStartRelease()
{
  // Nothing of native output was committed: the capture is let go as it was made, and the GUI is
  // not composed for it any more
  if (m_outputHandover.HoldsOutput())
    m_outputHandover.LetGo();
  SetGuiCompositing(0);
  // The window may hold the frame that was drawn: the GUI is drawn over all of it again
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDisable(GL_SCISSOR_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glEnable(GL_SCISSOR_TEST);
  if (auto* gui = CServiceBroker::GetGUI())
    gui->GetWindowManager().MarkDirty();
}

bool CWinSystemGbmGLESContext::DVModeMoves(const RESOLUTION_INFO& res)
{
  // (the change of mode that VideoPlayer told of for a video that opens and goes out natively)
  bool nativeOpens = false;
  if (const int told = g_modeChangeResolution;
      g_modeChangeOutput == static_cast<int>(DVBRIDGE::OpenedOutput::NATIVE_DV) && told >= 0)
  {
    const RESOLUTION_INFO& asked =
        CDisplaySettings::GetInstance().GetResolutionInfo(static_cast<RESOLUTION>(told));
    nativeOpens = asked.strId == res.strId && asked.iScreenWidth == res.iScreenWidth &&
                  asked.iScreenHeight == res.iScreenHeight && asked.dwFlags == res.dwFlags;
  }
  CDVModeMove::State state;
  state.captured = m_outputHandover.HoldsOutput();
  state.transportLive = m_outputHandover.TransportOn();
  state.disabled = NativeDVOutputDisabled();
  state.joins = state.captured && DVModeChangeJoins(m_outputHandover, res);
  // (Hades: and of the size that native output was taken in)
  state.transportMode = state.joins && DVTransportModeOf(res) &&
                        res.iScreenWidth == m_dvRaster.width &&
                        res.iScreenHeight == m_dvRaster.height;
  state.rendererNative = m_dvRendererNative;
  state.endWaits = m_dvEndDeferred;
  state.nativeOpens = nativeOpens;
  state.linkFromScratch = m_outputHandover.HeldLinkFromScratch();
  // Hades: ... and never for a video that goes out in another Dolby Vision signal
  state.otherSignal = !HeldSignalIsNow();
  // Hades: the menus in Dolby Vision (CDVMenus), and whether a video opens with this change
  state.menus = m_dvMenus;
  state.videoOpens = OutputToldFor(res) != 0;
  // Hades: ... and whether that video is SDR, which they carry with the setting for it in the signal that they go
  // out in (CDVMenus::CarriesSdr(); its renderer may still not take it: then their transport ends after the move,
  // in the new mode)
  state.sdrOpens = m_dvMenus &&
                   OutputToldFor(res) == static_cast<int>(DVBRIDGE::OpenedOutput::ORDINARY) &&
                   g_dvStreamSdr && DVMenusSdrSetting() && HeldSignalIsNow();
  if (!CDVModeMove::Moves(state))
    return false;
  // As HoldModeChange() chooses a mode: selected, and the next commit carries it (a modeset
  // allowed); the other subsystems are told with that commit, the first frame of the next video
  // that goes out natively (or the restoration of the ordinary output, if none does)
  VideoSeen();
  if (!m_DRM->SetMode(res))
    return false;
  m_DRM->SetVideoMode(res, nullptr);
  m_modeAnnounce.Held();
  m_dvMovePending = true;
  // The end of the video before waited for this change: the output is kept for the video that
  // opens, until its renderer is configured
  if (m_dvEndDeferred.exchange(false))
  {
    m_dvHandOverUntil =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(CDVModeMove::WAIT_MS);
    m_dvHandOver = true;
  }
  ResetOutputDepth();
  CRenderSystemGLES::ResetRenderSystem(res.iWidth, res.iHeight);
  // Hades: the next frame of the menus carries it: one is drawn now
  if (m_dvMenus)
  {
    if (auto* gui = CServiceBroker::GetGUI())
      gui->GetWindowManager().MarkDirty();
    CLog::Log(LOGINFO,
              "DVBridge: the menus in Dolby Vision go on into the mode {}x{} @ {:.3f} Hz{}: their next "
              "frame carries the change of mode, in one commit",
              res.iScreenWidth, res.iScreenHeight, res.fRefreshRate,
              nativeOpens      ? ", of the native Dolby Vision video that opens and takes the output from them"
              : state.sdrOpens ? ", of the SDR video that opens and goes out with them"
                               : "");
    return true;
  }
  CLog::Log(LOGINFO,
            "DVBridge: native Dolby Vision output goes on into the mode {}x{} @ {:.3f} Hz of the "
            "video that takes it{}: its next frame carries the change of mode, in one commit",
            res.iScreenWidth, res.iScreenHeight, res.fRefreshRate,
            m_dvHandOver ? " next" : "");
  return true;
}

void CWinSystemGbmGLESContext::HoldEndOfVideo()
{
  // (native Dolby Vision that ends waits its own way: EndDVBridgeAfterVideo())
  if (m_outputHandover.HoldsOutput() || m_modeHold.Holding() != CModeChangeHold::Kind::NONE)
    return;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm ? drm->GetConnector() : nullptr;
  // The HDR signalling that the display has: what the driver took with the last commit it
  // accepted (the values of the properties are kept from those commits)
  const bool hdrOnScreen =
      connector && connector->GetPropertyValue("HDR_OUTPUT_METADATA").value_or(0) != 0;
  RESOLUTION_INFO target;
  if (!hdrOnScreen || !ModeAfterVideo(target) ||
      !CModeChangeHold::StopHolds(hdrOnScreen, true, ModeChangeOf(target)))
    return;
  m_modeHold.Stop(NowMs());
  CLog::Log(LOGINFO,
            "The end of the HDR signalling of the video waits for the change of mode to {}x{} @ "
            "{:.3f} Hz that follows (at most {} ms), to go out in one commit with it",
            target.iScreenWidth, target.iScreenHeight, target.fRefreshRate,
            CModeChangeHold::STOP_MS);
}

bool CWinSystemGbmGLESContext::ModeHoldCommits()
{
  if (m_modeHold.Holding() == CModeChangeHold::Kind::NONE)
    return true;
  if (!m_modeHold.Commits(NowMs()))
    return false;
  TellModeHoldEnd();
  return true;
}

void CWinSystemGbmGLESContext::VideoOutputConfigured()
{
  if (m_modeHold.Configured())
    TellModeHoldEnd();
}

bool CWinSystemGbmGLESContext::DestroyWindow()
{
#ifdef HAVE_DVBRIDGE
  // A restoration that waits for the change of mode after a video, or that has failed so far, is
  // made while the window is still there: Kodi can stop (quit, restart, power off) without a
  // change of mode, and its window goes before its window system, whose end restores too late.
  // (Hades: not where SetFullScreen() makes it after the new window, with the change of mode:
  // RestoreDVInNewWindow())
  if (m_outputHandover.HoldsOutput() && !m_dvRestoreInNewWindow)
    EndDVBridge(false);
  // Hades: nothing waits for a window that goes (the next commit is of another one)
  if (m_modeHold.Cancel())
    TellModeHoldEnd();
#endif
  // Hades: the GL objects of interlaced, with their context current
  ReleaseStereoRows();
  return CWinSystemGbmEGLContext::DestroyWindow();
}

// Hades: Dolby Vision for the menus (videoscreen.hadesdvmenus; CDVMenus, dvbridge_graphics.h)
namespace
{
bool DVMenusSetting()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  return BoolSetting(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVMENUS, false);
}

// native output turned off in the settings, as they say now (CWinSystemGbm::DVTurnedOff() is read for each
// video, and is that of the last one)
bool DVNativeSettingOff()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  return !BoolSetting(settings, CSettings::SETTING_VIDEOSCREEN_HADESDVNATIVE, true);
}

// advancedsettings.xml asks for partial redraws of the GUI: the GUI's FBO, cleared for each frame, would hold
// only what changed, and a frame of the menus is made of all of it
bool DVMenusPartialRedraws()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
  return advanced && (advanced->m_guiAlgorithmDirtyRegions == DIRTYREGION_SOLVER_UNION ||
                      advanced->m_guiAlgorithmDirtyRegions == DIRTYREGION_SOLVER_COST_REDUCTION);
}

// a reason that lasts is told as information; one that passes on its own (a video, what a video left, the
// display asleep or looked at again), only for debugging
bool DVMenusReasonLasts(CDVMenus::Why why)
{
  using Why = CDVMenus::Why;
  return why != Why::NONE && why != Why::SETTING && why != Why::VIDEO && why != Why::BUSY &&
         why != Why::ASLEEP && why != Why::LOOK;
}

// how long a display that sent a hot-plug event is left to settle before it is looked at for the menus
constexpr int64_t DV_MENUS_SETTLE_MS = 3000;
// how long after a wake from a suspend the menus wait
constexpr auto DV_MENUS_AFTER_WAKE = std::chrono::seconds(5);
// Hades (3.0.1): the part of the screen under the GUI up to which its composite is drawn in the tiles that
// it reaches: the fragments left out are those it discards. (Half of it before: the player information,
// which takes some 70 % of the screen, was composited over the whole of it at every picture.)
constexpr unsigned int TILES_MOST_PERCENT = 90;
} // namespace

void CWinSystemGbmGLESContext::HdrTilesUpdate(bool dolbyVision)
{
  // (GLES 3: the mask maker reads the GUI texture with texelFetch and the result back with a fence)
  if (m_renderableType != EGL_OPENGL_ES3_BIT)
    return;
  if (m_hdrMaskPending && m_guiMask)
  {
    unsigned int columns = 0, rows = 0, serial = 0;
    m_hdrTiles.resize(DVBRIDGE_GUIMASK_TILES_MAX);
    const int polled =
        dvbridge_guimask_poll(m_guiMask, m_hdrTiles.data(), &columns, &rows, &serial);
    if (polled != 0)
      m_hdrMaskPending = false;
    // (a mask is the one of a GUI that has not been drawn since it was asked for)
    if (polled == 1 && serial == m_guiGen)
    {
      m_tilesKind = m_hdrMaskDv ? TILES_GUI_DV : TILES_GUI_HDR;
      // (the composite of the Dolby Vision frames draws the texture's last row on the window's
      // first and its first on the last: the rows of the tiles are turned over, which needs the
      // rows to be whole tiles of the window)
      bool usable = true;
      if (m_hdrMaskDv)
      {
        usable = rows * DVBRIDGE_SOURCE_TILE == static_cast<unsigned int>(m_guiFboHeight);
        for (unsigned int y = 0; usable && y < rows / 2; ++y)
          std::swap_ranges(m_hdrTiles.begin() + static_cast<size_t>(y) * columns,
                           m_hdrTiles.begin() + static_cast<size_t>(y + 1) * columns,
                           m_hdrTiles.begin() + static_cast<size_t>(rows - 1 - y) * columns);
      }
      m_tilesRects.assign(DVBRIDGE_TILE_RECTS_MAX, dvbridge_tile_rect{});
      int n = usable ? dvbridge_tiles_merge(m_hdrTiles.data(), columns, rows, m_tilesRects.data(),
                                            DVBRIDGE_TILE_RECTS_MAX, TILES_MOST_PERCENT)
                     : -1;
      // Hades: more rectangles than the composite takes, over HDR10 or HLG (a subtitle: its words, a
      // tile or more apart, in rows of tiles that its letters fill unevenly): the one rectangle that
      // bounds the marked tiles, the same bytes as the whole quad over the band of the subtitle
      // (dvbridge_tiles_bounds()). The composite of the Dolby Vision frames keeps the whole quad.
      if (n < 0 && usable && !m_hdrMaskDv)
        n = dvbridge_tiles_bounds(m_hdrTiles.data(), columns, rows, m_tilesRects.data(),
                                  TILES_MOST_PERCENT);
      m_tilesRects.resize(n > 0 ? static_cast<size_t>(n) : 0);
      m_tilesUse = n > 0;
      m_tilesGen = serial;
    }
  }
  // asked for at the first frame of a content of the GUI whose pass was left out: a GUI that
  // changes in every frame never pays for it
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
  // (the Dolby Vision composite has the mask of the packer's pass 7 where the frame has one)
  const bool have = m_tilesGen == m_guiGen &&
                    (dolbyVision ? (m_tilesKind == TILES_PACKER || m_tilesKind == TILES_GUI_DV)
                                 : m_tilesKind == TILES_GUI_HDR);
  if (!m_guiReusing || m_hdrMaskPending || have || (dolbyVision && m_packerTried) || !advanced ||
      !advanced->m_videoDVGuiScissor || !m_guiFbo.IsValid())
    return;
  if (!m_guiMask)
  {
    m_guiMask = dvbridge_guimask_create();
    if (!m_guiMask)
    {
      CLog::Log(LOGINFO, "HDR GUI: the tile mask of the GUI could not be made on this GPU: the "
                         "composite is drawn over the whole screen (video/dvguiscissor)");
      m_tilesGen = m_guiGen; // (not asked for again for this content)
      m_tilesKind = dolbyVision ? TILES_GUI_DV : TILES_GUI_HDR;
      m_tilesUse = false;
      return;
    }
  }
  if (dvbridge_guimask_request(m_guiMask, m_guiFbo.Texture(), m_guiFboWidth, m_guiFboHeight,
                               m_guiGen))
  {
    m_hdrMaskPending = true;
    m_hdrMaskDv = dolbyVision;
  }
}

void CWinSystemGbmGLESContext::DVCoverMaskUpdate(bool wanted)
{
  // (GLES 3: the mask maker reads the GUI texture with texelFetch and the result back with a fence)
  if (m_renderableType != EGL_OPENGL_ES3_BIT)
    return;
  if (m_coverPending && m_coverMask)
  {
    unsigned int columns = 0, rows = 0, serial = 0;
    m_coverTiles.resize(DVBRIDGE_GUIMASK_TILES_MAX);
    const int polled =
        dvbridge_guimask_poll(m_coverMask, m_coverTiles.data(), &columns, &rows, &serial);
    // (a mask of the size asked for: its box, empty where nothing is drawn)
    if (polled == 1 && !m_coverStale &&
        columns == static_cast<unsigned int>((m_coverWidth + 15) / 16) &&
        rows == static_cast<unsigned int>((m_coverHeight + 15) / 16))
    {
      if (!dvbridge_guimask_raster_box(m_coverTiles.data(), columns, rows, m_coverWidth,
                                       m_coverHeight, m_coverBox.data()))
        m_coverBox = {0, 0, 0, 0};
      // (Hades: a box of the raster of 3840x2160, taken outwards to the one of 1920x1080)
      else if (m_dvRaster.width != DVBRIDGE::TRANSPORT_WIDTH)
        m_coverBox = {m_coverBox[0] / 2, m_coverBox[1] / 2, (m_coverBox[2] + 1) / 2,
                      (m_coverBox[3] + 1) / 2};
      m_coverGen = serial;
      m_coverKnown = true;
    }
    if (polled != 0)
    {
      m_coverPending = false;
      m_coverStale = false;
    }
  }
  if (!wanted || m_coverPending || m_coverFailed || (m_coverKnown && m_coverGen == m_guiGen) ||
      !m_guiFbo.IsValid())
    return;
  if (!m_coverMask)
  {
    m_coverMask = dvbridge_guimask_create();
    if (!m_coverMask)
    {
      m_coverFailed = true;
      CLog::Log(LOGINFO,
                "DVBridge: the tile mask of the GUI cannot be made on this GPU: a frame "
                "presented a frame ahead with something drawn over the picture takes every "
                "edge with bars into the active area that the display is sent");
      return;
    }
  }
  if (dvbridge_guimask_request(m_coverMask, m_guiFbo.Texture(), m_guiFboWidth, m_guiFboHeight,
                               m_guiGen))
  {
    m_coverPending = true;
    m_coverWidth = m_guiFboWidth;
    m_coverHeight = m_guiFboHeight;
  }
}

bool CWinSystemGbmGLESContext::DVCoverBox(std::array<int, 4>& box)
{
  const std::array<int, 4> RASTER{0, 0, m_dvRaster.width, m_dvRaster.height};
  box = {0, 0, 0, 0};
  const auto add = [&box](const std::array<int, 4>& b)
  {
    if (b[2] <= b[0] || b[3] <= b[1])
      return;
    if (box[2] <= box[0] || box[3] <= box[1])
    {
      box = b;
      return;
    }
    box = {std::min(box[0], b[0]), std::min(box[1], b[1]), std::max(box[2], b[2]),
           std::max(box[3], b[3])};
  };
  bool supposed = false;
  DVCoverMaskUpdate(m_dvGuiOver);
  if (m_dvGuiOver)
  {
    if (m_coverKnown && m_coverGen == m_guiGen)
      add(m_coverBox);
    else
    {
      supposed = true;
      add(m_coverKnown ? m_coverBox : RASTER);
    }
  }
  if (m_dvOverlaysOver)
    add(m_dvOverlayBox);
  // (something said it drew over the picture, and nothing of it is known: the whole raster)
  if (!m_dvGuiOver && !m_dvOverlaysOver && !m_dvOverlaysEmpty)
  {
    supposed = true;
    add(RASTER);
  }
  if (supposed)
    m_dvStats.coverSupposed++;
  else
    m_dvStats.coverMeasured++;
  return supposed;
}

void CWinSystemGbmGLESContext::DVTilesUpdate(bool wanted)
{
  if (!m_dvBridge)
    return;
  if (m_tilesPending)
  {
    uint8_t mask[DVBRIDGE_SOURCE_TILE_COLUMNS * DVBRIDGE_SOURCE_TILE_ROWS];
    unsigned int serial = 0;
    const int polled = m_dvBridge->PollDrawnTiles(mask, serial);
    if (polled != 0)
      m_tilesPending = false;
    // (a mask is the one of a GUI that has not been drawn since it was asked for, else it says
    // nothing of this one)
    if (polled == 1 && serial == m_guiGen)
    {
      m_tilesKind = TILES_PACKER;
      m_tilesRects.assign(DVBRIDGE_TILE_RECTS_MAX, dvbridge_tile_rect{});
      // (more than 24 rectangles, or marked tiles over TILES_MOST_PERCENT of them: the whole quad)
      const int n =
          dvbridge_tiles_merge(mask, DVBRIDGE_SOURCE_TILE_COLUMNS, DVBRIDGE_SOURCE_TILE_ROWS,
                               m_tilesRects.data(), DVBRIDGE_TILE_RECTS_MAX, TILES_MOST_PERCENT);
      m_tilesRects.resize(n > 0 ? static_cast<size_t>(n) : 0);
      m_tilesUse = n > 0;
      m_tilesGen = serial;
    }
  }
  const bool have =
      m_tilesGen == m_guiGen && (m_tilesKind == TILES_PACKER || m_tilesKind == TILES_GUI_DV);
  if (wanted && !m_tilesPending && !have && m_dvBridge->RequestDrawnTiles(m_guiGen))
    m_tilesPending = true;
  // (a frame without a pass 7 mask to ask for, the converted transport: the mask of the GUI texture
  // is made for it, HdrTilesUpdate())
  m_packerTried = wanted && (m_tilesPending || have);
}

CDVGuiReuse::Facts CWinSystemGbmGLESContext::GuiReuseFacts() const
{
  CDVGuiReuse::Facts f;
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
  f.setting = !advanced || advanced->m_videoDVGuiReuse;
  f.native = m_outputHandover.HoldsOutput();
  f.compositing = m_guiCompositing && m_compositeShader != nullptr;
  f.fboReady = m_guiFbo.IsValid() && m_guiFboWidth == m_nWidth && m_guiFboHeight == m_nHeight;
  f.menus = m_dvMenus || DVMenusSetting();
  f.partial = DVMenusPartialRedraws();
  f.stereo = const_cast<CWinSystemGbmGLESContext*>(this)->GetGfxContext().GetStereoMode() !=
             RenderStereoMode::OFF;
  // (Hades: the debug information; the subtitles mark the GUI dirty where they change)
  f.overlays = m_guiPassDebug;
  f.seen = m_guiSeen;
  f.video = m_guiVideoLast;
  return f;
}

bool CWinSystemGbmGLESContext::GuiPassReusable() const
{
  return CDVGuiReuse::Check(GuiReuseFacts()) == CDVGuiReuse::Why::NONE;
}

void CWinSystemGbmGLESContext::DVGuiReuseTell()
{
  // once a frame, where the GUI is composited: what is told is a change of the reason
  const std::string text =
      m_dvGuiReuse.Declined(CDVGuiReuse::Check(GuiReuseFacts()), m_outputHandover.HoldsOutput());
  if (!text.empty())
    CLog::Log(LOGINFO, "{}", text);
}

CDVMenus::State CWinSystemGbmGLESContext::DVMenusState(bool forStart, bool forSdr)
{
  CDVMenus::State s;
  s.setting = DVMenusSetting();
  s.nativeOff = DVNativeSettingOff();
  s.disabled = NativeDVOutputDisabled();
  const auto now = std::chrono::steady_clock::now();
  s.asleep = m_displayAsleep ||
             (m_wokeAt != std::chrono::steady_clock::time_point{} && now - m_wokeAt < DV_MENUS_AFTER_WAKE);
  s.stereo = GetGfxContext().GetStereoMode() != RenderStereoMode::OFF;
  s.regions = DVMenusPartialRedraws();
  s.sdrVideo = m_dvMenusSdr;
  s.sdrSetting = DVMenusSdrSetting() ||
                 (s.sdrVideo && m_sdrSelection.Carries(DVBRIDGE::VideoNumber()));
  // Hades: ... and whether the user did not keep them in the signal that they hold the output in
  // (CDVMenusKeep::Refused())
  if (!forStart)
  {
    s.refused = CDVMenusKeep::Refused(DVMenusKeptMask(), DVMenusHeldSignalBit());
    return s;
  }
  const auto& components = CServiceBroker::GetAppComponents();
  const auto player = components.GetComponent<CApplicationPlayer>();
  // The explicit request is made from this video's SDR renderer. A game,
  // a native video and a mode change still preclude the menu transport.
  s.video = (player && ((!forSdr && player->IsPlayingVideo()) || player->IsPlayingGame())) ||
            m_dvRendererNative || g_modeChangeOutput != 0;
  // (what is left of a video on the output, a change of mode held, an output that a flip that did not come
  // turned off; and the composition of the GUI over HDR, which the renderer of an HDR video has on)
  // (and the output that the Dolby Vision signal set up for a video that has not taken it yet:
  // CDVStartSignal)
  // (Hades: not the HDR signalling and the composite of the menus in HDR10, which end before these start,
  // DVMenusUpdate(); what else may be on the output is asked as without them)
  const bool hdr10Menus = m_hdr10Menus;
  s.busy = (hdr10Menus ? m_modeHold.Holding() != CModeChangeHold::Kind::NONE || NativeDVOutputInUse()
                       : CWinSystemGbm::OutputMoveBlocked()) ||
           m_dvEndDeferred || m_dvMovePending || m_dvHandOver || m_dvStartWaits || m_flipOutputOff ||
           (m_guiCompositing && !hdr10Menus) || DisplaySwitching();
  s.looked = DVMenusDisplayLooked();
  s.window = m_nWidth == DVBRIDGE::TRANSPORT_WIDTH && m_nHeight == DVBRIDGE::TRANSPORT_HEIGHT &&
             GetOutputBitDepth() == 8 && m_renderableType == EGL_OPENGL_ES3_BIT;
  // Hades: in the signal that a video would go out in now: Standard and the HDMI 1.4b signalling with metadata,
  // Low-Latency without, where its target can be used for them
  const DV_DISPLAY::Signal signal = NativeDVSignal();
  s.signal = signal != DV_DISPLAY::Signal::LOW_LATENCY || DVMenusLowLatencyMapping(nullptr);
  // ... and whether the user did not keep them in it
  s.refused = CDVMenusKeep::Refused(DVMenusKeptMask(),
                                    signal == DV_DISPLAY::Signal::LOW_LATENCY ? CDVMenusKeep::LOW_LATENCY
                                    : signal == DV_DISPLAY::Signal::HDMI14B   ? CDVMenusKeep::HDMI14B
                                                                              : CDVMenusKeep::STANDARD);
  // (asked last, by DVMenusUpdate(): SupportsNativeDVOutput() logs what changes in it)
  s.possible = true;
  return s;
}

void CWinSystemGbmGLESContext::DVMenusUpdate()
{
  m_dvMenusTarget = false;
  // Hades: a pass of the GUI (the framebuffer of an SDR video that goes out with them is cleared once in each),
  // and that framebuffer given back once none goes out with them
  ++m_dvMenusSdrPass;
  if (!m_dvMenusSdr && !m_sdrAsHdr10 && m_dvMenusSdrFbo.IsValid())
    DVMenusReleaseSdrFbo();
  DVMenusKeepStep();
  if (m_dvMenus)
  {
    const auto& components = CServiceBroker::GetAppComponents();
    const auto player = components.GetComponent<CApplicationPlayer>();
    const CDVMenus::State state = DVMenusState(false);
    const auto why = CDVMenus::Stays(state, DVMenusHotplugs() != m_dvMenusHotplugs,
                                     player && player->IsPlayingGame());
    if (why != CDVMenus::Why::NONE)
      DVMenusEnd(CDVMenus::Text(why), false);
    // Hades: an SDR video whose pictures cannot be drawn under them (no framebuffer could be made for them)
    else if (m_dvMenusSdr && m_dvMenusSdrFboFailed)
      DVMenusEnd("no framebuffer could be made for the pictures of the SDR video that went out with them", true);
    // Hades: ... and whether an SDR picture may go out with them (SdrInDVMenus())
    m_dvMenusSdrOpen = m_dvMenus && state.sdrSetting;
    return;
  }
  m_dvMenusSdrOpen = false;
  // (while they are off, asked twice a second at most; nothing at all while the setting is off, which is the
  // default, but that turning it off and on again forgives what failed)
  const auto now = std::chrono::steady_clock::now();
  if (now - m_dvMenusAsked < std::chrono::milliseconds(500))
    return;
  m_dvMenusAsked = now;
  if (!DVMenusSetting())
  {
    if (m_dvMenusPolicy.Failures())
      m_dvMenusPolicy.Forgive();
    m_dvMenusPolicy.TellAgain();
    // (Hades: ... and the menus may go out in HDR10: CHdr10Menus::GivesWay())
    m_dvMenusLetHdr10 = true;
    return;
  }
  CDVMenus::State s = DVMenusState(true);
  // a display that sent a hot-plug event is looked at once it has settled, while nothing plays (as a video
  // that starts looks at it): it may have dropped Dolby Vision, or be another one
  if (!s.looked && !s.video)
  {
    bool another = false;
    if (DVMenusLookAtDisplay(DV_MENUS_SETTLE_MS, another))
    {
      s.looked = DVMenusDisplayLooked();
      if (another && m_dvMenusPolicy.Failures())
      {
        m_dvMenusPolicy.Forgive();
        CLog::Log(LOGINFO, "DVBridge: the display changed: the menus in Dolby Vision are tried again");
      }
    }
  }
  const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
  const bool waiting = m_dvMenusPolicy.Waiting(nowMs);
  auto why = CDVMenus::Start(s, waiting);
  if (why == CDVMenus::Why::NONE)
  {
    s.possible = SupportsNativeDVOutput();
    why = CDVMenus::Start(s, waiting);
  }
  // Hades: the menus go out in HDR10 only where they cannot go out in Dolby Vision for a reason that lasts
  // (CHdr10Menus::GivesWay()); where they can, HDR10 ends first, and they start with the next look
  if (const auto way = CHdr10Menus::GivesWay(why, m_dvMenusPolicy.Failures()))
    m_dvMenusLetHdr10 = *way;
  if (why == CDVMenus::Why::NONE && m_hdr10Menus)
  {
    Hdr10MenusEnd("the menus can go out in Dolby Vision, which comes first", false);
    return;
  }
  if (why == CDVMenus::Why::NONE)
  {
    if (!DVMenusBegin())
    {
      m_dvMenusPolicy.Failed(nowMs);
      m_dvMenusPolicy.TellAgain();
      CLog::Log(LOGWARNING,
                "DVBridge: the menus could not go out in Dolby Vision (native output did not start: the "
                "line above says why); they stay as they are, and are tried again later");
    }
    return;
  }
  if (m_dvMenusPolicy.Tell(why))
    CLog::Log(DVMenusReasonLasts(why) ? LOGINFO : LOGDEBUG,
              "DVBridge: the menus do not go out in Dolby Vision: {}", CDVMenus::Text(why));
}

// Hades: turning "Dolby Vision for the menus" on is kept only if the user says so (CDVMenusKeep),
// as Kodi asks for a change of resolution: a display that takes the transport badly shows a black
// picture, and the setting that did it is in the menus that cannot be seen. The question is asked
// once the menus have gone out and the display had a moment to show them; it is put by the
// application thread (not from within a frame), and anything but a yes turns the setting off, which
// ends the menus by itself
// (CDVMenus::Stays()).
void CWinSystemGbmGLESContext::DVMenusKeepStep()
{
  if (m_dvMenusKeep.Asking())
    return;
  const auto now = std::chrono::steady_clock::now();
  if (now - m_dvMenusKeepAt < std::chrono::milliseconds(250))
    return;
  m_dvMenusKeepAt = now;
  const auto nowMs =
      std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
  const bool setting = DVMenusSetting();
  const bool wasArmed = m_dvMenusKeep.Armed();
  m_dvMenusKeep.Observe(setting, nowMs);
  // Hades: the signal that the menus hold the output in (CDVMenusKeep: each signal is kept on its own)
  const int signal = m_dvMenus ? DVMenusHeldSignalBit() : 0;
  if (!wasArmed && m_dvMenusKeep.Armed())
  {
    CLog::Log(
        LOGINFO,
        "DVBridge: Dolby Vision for the menus was turned on: once the menus go out, the user is "
        "asked to keep it, and it goes back to off unless they say yes");
    // (Hades: from no answer: kept in no signal, and not kept in none)
    DVMenusSetKept(0);

    // Explain a dormant setting once, on the user's off-to-on change. A movie can
    // switch to the transport size independently of the desktop resolution.
    if (m_nWidth > 0 && m_nHeight > 0 &&
        (m_nWidth != DVBRIDGE::TRANSPORT_WIDTH || m_nHeight != DVBRIDGE::TRANSPORT_HEIGHT) &&
        CDVMenus::Start(DVMenusState(true), false) == CDVMenus::Why::WINDOW)
    {
      const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
      CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info,
                                           strings.Get(14220) + " > " + strings.Get(169),
                                           strings.Get(65803), 8000, false);
    }
  }
  // Hades: ... or the menus went out in a signal that has no answer (a display or a setting changed since
  // the setting was turned on): the question is asked for that signal
  else if (setting && signal && m_dvMenusShown && !m_dvMenusKeep.Armed() &&
           CDVMenusKeep::Asks(DVMenusKeptMask(), signal))
  {
    m_dvMenusKeep.NewSignal(nowMs);
    CLog::Log(LOGINFO,
              "DVBridge: the menus go out in {}, which they were not kept in yet: once they have shown "
              "for a moment, the user is asked to keep them in it, and they leave it unless they say yes",
              CDVMenusKeep::SignalName(signal));
  }
  // A per-video request never initiates a display test. Remember only
  // a signal already shown and accepted on this connection.
  if (m_sdrSelection.Seen() &&
      (!setting || m_dvMenusKeep.Armed() || m_displayAsleep || m_dvMenusHotplugs != DVMenusHotplugs()))
    m_sdrSelection.Forget();
  else if (setting && signal && m_dvMenusShown && !m_dvMenusKeep.Armed() && !m_displayAsleep &&
           DVMenusDisplayLooked() &&
           m_dvMenusHotplugs == DVMenusHotplugs() && CDVMenusKeep::Kept(DVMenusKeptMask(), signal))
    m_sdrSelection.Seen(signal, m_dvMenusHotplugs);

  if (const auto video = m_sdrSelection.ReviewDue();
      video && !g_modeChangeOutput && !m_dvMovePending &&
      m_modeHold.Holding() == CModeChangeHold::Kind::NONE)
  {
    m_sdrSelection.Review(0);
    if (m_videoOutputUp && CanSelectSdrDV(video) && SupportsNativeDVOutput(true))
      m_sdrSelection.Offer(video, DVBRIDGE::SdrAction::TO_DV);
  }

  if (!m_dvMenusKeep.Armed())
    return;

  CDVMenusKeep::Input in;
  in.setting = setting;
  in.live = m_dvMenus && m_dvMenusShown && CDVMenusKeep::Asks(DVMenusKeptMask(), signal);
  in.liveForMs =
      in.live
          ? std::chrono::duration_cast<std::chrono::milliseconds>(now - m_dvMenusShownAt).count()
          : 0;
  in.nowMs = nowMs;
  const auto gui = CServiceBroker::GetGUI();
  const auto dialog =
      gui ? gui->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO) : nullptr;
  in.canShow = gui && gui->GetSkinInfo() && dialog && !dialog->IsDialogRunning() &&
               !gui->GetWindowManager().HasModalDialog(true) && !g_application.IsStopping();
  switch (m_dvMenusKeep.Next(in))
  {
    case CDVMenusKeep::Step::NOTHING:
      return;
    case CDVMenusKeep::Step::DROP_OFF:
      CLog::Log(LOGINFO,
                "DVBridge: Dolby Vision for the menus was turned off again: nobody is asked");
      return;
    case CDVMenusKeep::Step::DROP_LATE:
      CLog::Log(
          LOGINFO,
          "DVBridge: Dolby Vision for the menus was turned on {} minutes ago and the menus did not "
          "go out in that time (the lines above say why): nobody is asked, and the setting stays "
          "on",
          CDVMenusKeep::ARMED_MAX_MS / 60000);
      return;
    case CDVMenusKeep::Step::REVERT_NOT_SHOWN:
      // Hades: for a new signal, they are not kept in it; the setting stays on for the others
      if (m_dvMenusKeep.ForSignal())
      {
        CLog::Log(LOGWARNING,
                  "DVBridge: the menus are not kept in {}: the question could not be shown for {} s "
                  "(another dialog stayed open); they leave it, and go on in Dolby Vision in the signals "
                  "that they were kept in",
                  CDVMenusKeep::SignalName(signal), CDVMenusKeep::NOT_SHOWN_MAX_MS / 1000);
        DVMenusSetKept(CDVMenusKeep::AfterAnswer(DVMenusKeptMask(), signal, true, false));
        return;
      }
      CLog::Log(LOGWARNING,
                "DVBridge: Dolby Vision for the menus is not kept: the question could not be shown "
                "for {} "
                "s (another dialog stayed open); the setting goes back to off",
                CDVMenusKeep::NOT_SHOWN_MAX_MS / 1000);
      if (const auto settings = CServiceBroker::GetSettingsComponent()
                                    ? CServiceBroker::GetSettingsComponent()->GetSettings()
                                    : nullptr)
      {
        settings->SetBool(CSettings::SETTING_VIDEOSCREEN_HADESDVMENUS, false);
        settings->Save();
      }
      return;
    case CDVMenusKeep::Step::ASK:
      // (Hades: the signal that it is put for: DVMenusAskKeep())
      m_dvMenusKeepSignal = signal;
      m_dvMenusKeepForSignal = m_dvMenusKeep.ForSignal();
      break;
  }

  // (posted: the question blocks, and a frame is not the place; the application thread runs it
  // between two frames, and the window system is the one of then)
  const auto messenger = CServiceBroker::GetAppMessenger();
  if (!messenger)
  {
    m_dvMenusKeep.Abandon();
    return;
  }
  struct Call
  {
    KODI::MESSAGING::ThreadMessageCallback message;
  };
  auto* call = new Call{};
  call->message.userptr = call;
  // (Hades: freed if Kodi stops before it is run)
  call->message.discard = [](void* data) { delete static_cast<Call*>(data); };
  call->message.callback = [](void* data)
  {
    std::unique_ptr<Call> owned(static_cast<Call*>(data));
    if (auto* gbm = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem()))
      gbm->DVMenusAskKeep();
  };
  messenger->PostMsg(TMSG_CALLBACK, -1, -1, &call->message);
}

void CWinSystemGbmGLESContext::DVMenusAskKeep()
{
  namespace HELPERS = KODI::MESSAGING::HELPERS;
  const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now().time_since_epoch())
                         .count();
  if (g_application.IsStopping())
  {
    m_dvMenusKeep.Abandon();
    return;
  }
  const auto gui = CServiceBroker::GetGUI();
  const auto dialog =
      gui ? gui->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO) : nullptr;
  // (what was true when it was posted may not be now: another question is open, or the menus are
  // gone)
  if (!dialog || dialog->IsDialogRunning() || !(m_dvMenus && m_dvMenusShown))
  {
    m_dvMenusKeep.NotAsked(nowMs);
    return;
  }

  // Hades: for a signal that they were not kept in yet, the question names it (DVMenusKeepStep())
  const int signal = m_dvMenusKeepSignal;
  const bool forSignal = m_dvMenusKeepForSignal;
  const int forSignalText = signal == CDVMenusKeep::LOW_LATENCY ? 60441
                            : signal == CDVMenusKeep::HDMI14B   ? 60442
                                                                : 60440;
  std::string text = forSignal ? CGUIUtils::GetHadesString(forSignalText, forSignalText)
                               : CGUIUtils::GetHadesString(60992, 52196);
  StringUtils::Replace(text, "{0}", std::to_string(CDVMenusKeep::ASK_SECONDS));
  CLog::Log(LOGINFO, "DVBridge: the user is asked to keep Dolby Vision for the menus{} ({} s)",
            forSignal ? StringUtils::Format(" in {}", CDVMenusKeep::SignalName(signal)) : std::string(),
            CDVMenusKeep::ASK_SECONDS);
  // (the default button is "No": a dialog that something else closes answers no, and only a press
  // of "Yes" keeps the setting)
  const HELPERS::DialogResponse answer = HELPERS::ShowYesNoDialogText(
      CVariant{CGUIUtils::GetHadesString(60990, 52190)}, CVariant{text}, CVariant{}, CVariant{},
      CDVMenusKeep::ASK_SECONDS * 1000);
  if (g_application.IsStopping())
  {
    m_dvMenusKeep.Abandon();
    return;
  }
  const auto settings = CServiceBroker::GetSettingsComponent()
                            ? CServiceBroker::GetSettingsComponent()->GetSettings()
                            : nullptr;
  const bool on = settings && DVMenusSetting();
  const bool yes = answer == HELPERS::DialogResponse::CHOICE_YES;
  const bool off = m_dvMenusKeep.Answered(yes, on);
  const char* what = yes ? "yes"
                     : answer == HELPERS::DialogResponse::CHOICE_NO
                         ? "no, Back, or the time ran out"
                         : "no answer: the dialog was closed by something else";
  // Hades: for a new signal, a yes keeps them in it too, and anything else keeps them out of it only
  // (CDVMenusKeep::AfterAnswer()); the setting stays as it is
  if (forSignal)
  {
    if (!on)
      CLog::Log(LOGINFO,
                "DVBridge: Dolby Vision for the menus was turned off meanwhile ({}): nothing to keep",
                what);
    else if (yes)
      CLog::Log(LOGINFO, "DVBridge: the menus are kept in {} too: the user said yes",
                CDVMenusKeep::SignalName(signal));
    else
      CLog::Log(LOGWARNING,
                "DVBridge: the menus are not kept in {} ({}): they leave it, and go out in SDR whenever "
                "it is sent; in the signals that they were kept in they go on in Dolby Vision (turning "
                "the setting off and on asks again)",
                CDVMenusKeep::SignalName(signal), what);
    if (on)
      DVMenusSetKept(CDVMenusKeep::AfterAnswer(DVMenusKeptMask(), signal, true, yes));
    return;
  }
  if (yes)
  {
    CLog::Log(LOGINFO, "DVBridge: Dolby Vision for the menus is kept: the user said yes");
    // (Hades: in the signal that it was asked in; the first time that they go out in another one, the
    // user is asked again)
    DVMenusSetKept(CDVMenusKeep::AfterAnswer(DVMenusKeptMask(), signal, false, true));
  }
  else if (off)
  {
    CLog::Log(
        LOGWARNING,
        "DVBridge: Dolby Vision for the menus is not kept ({}): the setting goes back to off, and "
        "the ordinary output comes back",
        what);
    settings->SetBool(CSettings::SETTING_VIDEOSCREEN_HADESDVMENUS, false);
    if (!settings->Save())
      CLog::Log(LOGWARNING,
                "DVBridge: the settings could not be saved with Dolby Vision for the menus off");
  }
  else
    CLog::Log(
        LOGINFO,
        "DVBridge: Dolby Vision for the menus was turned off meanwhile ({}): nothing to revert",
        what);
}

int CWinSystemGbmGLESContext::DVMenusKeptMask() const
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  return settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVMENUSKEPT)
             ? std::clamp(settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVMENUSKEPT), 0,
                          CDVMenusKeep::MASK_MAX)
             : CDVMenusKeep::STANDARD;
}

void CWinSystemGbmGLESContext::DVMenusSetKept(int mask)
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings || !settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVMENUSKEPT) ||
      settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVMENUSKEPT) == mask)
    return;
  settings->SetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVMENUSKEPT, mask);
  if (!settings->Save())
    CLog::Log(LOGWARNING, "DVBridge: the settings could not be saved with the signals that the menus "
                          "are kept in");
}

int CWinSystemGbmGLESContext::DVMenusHeldSignalBit() const
{
  if (!m_outputHandover.HoldsOutput() || m_outputHandover.HeldHdr10Tunnel())
    return 0;
  return m_outputHandover.HeldLowLatency() ? CDVMenusKeep::LOW_LATENCY
         : m_outputHandover.HeldHdmi14b()  ? CDVMenusKeep::HDMI14B
                                           : CDVMenusKeep::STANDARD;
}

bool CWinSystemGbmGLESContext::DVMenusLowLatencyMapping(dvbridge_hdr10_mapping* mapping,
                                                        bool* manual) const
{
  bool byHand = false;
  const dvbridge_hdr10_mapping target = DVLowLatencyTarget(DVDolbyVideoBlock(), byHand);
  const bool usable = target.enabled && dvbridge_hdr10_mapping_valid(&target);
  if (mapping)
    *mapping = usable ? target : dvbridge_hdr10_mapping{};
  if (manual)
    *manual = usable && byHand;
  return usable;
}

bool CWinSystemGbmGLESContext::DVMenusTakeLowLatencyMapping()
{
  dvbridge_hdr10_mapping mapping{};
  bool manual = false;
  if (!DVMenusLowLatencyMapping(&mapping, &manual))
    return false;
  m_dvLowLatencyMapping = mapping;
  m_dvLowLatencyMappingSet = true;
  m_dvLowLatencyManual = manual;
  return !m_outputHandover.HeldLowLatency() || !m_dvBridge ||
         m_dvBridge->LowLatencyMappingIs(m_dvLowLatencyMapping) ||
         m_dvBridge->SetLowLatency(&m_dvLowLatencyMapping);
}

bool CWinSystemGbmGLESContext::DVMenusBegin()
{
  // Hades: in Low-Latency, the mapping of the menus, which native output starts with (BeginDVBridge()): the
  // white of their GUI within the display's peak (GuiWhiteForOutput()), and the peak that an SDR video under
  // them is expanded to (CDVBridgeGLES::PrepareGraphics()); a video that takes the output from them brings its
  // own (TakeDVLowLatencyMapping())
  const DV_DISPLAY::Signal signal = NativeDVSignal();
  if (signal == DV_DISPLAY::Signal::LOW_LATENCY && !DVMenusTakeLowLatencyMapping())
    return false;
  if (!BeginDVBridge())
  {
    // (a capture made before what failed after it is given back)
    if (m_outputHandover.HoldsOutput())
      EndDVBridge();
    return false;
  }
  m_dvMenus = true;
  m_dvMenusShown = false;
  m_dvMenusFrames = 0;
  m_dvMenusWhite = 0;
  m_dvMenusPrepareFailed = false;
  m_dvMenusHotplugs = DVMenusHotplugs();
  m_dvMenusVideo = 0;
  m_dvFromMenus = false;
  m_dvMenusPolicy.Tell(CDVMenus::Why::NONE);
  // a frame now, which starts the transport
  if (auto* gui = CServiceBroker::GetGUI())
    gui->GetWindowManager().MarkDirty();
  CLog::Log(LOGINFO,
            "DVBridge: the menus go out in Dolby Vision from the next frame (Dolby Vision for the menus is "
            "on){}",
            signal == DV_DISPLAY::Signal::LOW_LATENCY
                ? StringUtils::Format(", in Low-Latency: without metadata, the GUI as the display shows it, "
                                      "within the peak of its Low-Latency target ({:.0f} cd/m2{})",
                                      m_dvLowLatencyMapping.peak,
                                      m_dvLowLatencyManual ? ", set by hand" : "")
            : signal == DV_DISPLAY::Signal::HDMI14B ? ", with the HDMI 1.4b signalling"
                                                    : "");
  // (Hades: where Low-Latency is sent because the display offers no other form, the user is told once)
  if (signal == DV_DISPLAY::Signal::LOW_LATENCY)
    DVLowLatencyOnlyUsed();
  return true;
}

void CWinSystemGbmGLESContext::DVMenusEnd(const char* why, bool failed)
{
  if (!m_dvMenus)
    return;
  const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now().time_since_epoch())
                         .count();
  if (failed || m_displayAsleep || m_dvMenusHotplugs != DVMenusHotplugs())
    m_sdrSelection.Forget();
  if (failed)
    m_dvMenusPolicy.Failed(nowMs);
  m_dvMenusPolicy.TellAgain();
  CLog::Log(failed ? LOGWARNING : LOGINFO,
            "DVBridge: the menus leave Dolby Vision ({} frames sent): {}{}", m_dvMenusFrames, why,
            failed ? (m_dvMenusPolicy.Failures() >= 3
                          ? "; not tried again until the display changes, the setting is turned off and "
                            "on, or Kodi starts again"
                          : "; tried again later")
                   : "");
  // (the ordinary output comes back; where the driver refuses the restoration, it is made again once a
  // second, as after a video: PresentRender())
  if (!EndDVBridge())
    CLog::Log(LOGWARNING, "DVBridge: the ordinary output could not be restored at once for the menus: "
                          "tried again");
  m_dvMenusVideo = 0;
}

void CWinSystemGbmGLESContext::DVMenusStop(const char* why)
{
  SdrMenusEnd();
  if (m_dvMenus)
    DVMenusEnd(why, false);
  // Hades: ... and the menus in HDR10, the same way (CHdr10Menus)
  Hdr10MenusEnd(why, false);
}

void CWinSystemGbmGLESContext::Hdr10MenusLeave(const char* why)
{
  SdrMenusEnd();
  Hdr10MenusEnd(why, false);
}

bool CWinSystemGbmGLESContext::DVMenusPrepare()
{
  if (!m_dvBridge || !m_compositeShader)
  {
    m_dvMenusPrepareFailed = true;
    return false;
  }
  // the white of the LUTs that compose the GUI now (videoscreen.hadesguiwhite, which applies at once)
  const int white = m_compositeShader->GetReferenceWhite();
  // Hades: the SDR video that goes out with them under the GUI, drawn in this pass (videoscreen.hadesdvsdrvideo),
  // expanded to HDR where that was asked for (videoscreen.hadesdvsdrexpand) and the shader converts exactly to PQ;
  // a change of either starts a scene, as a change of white does
  const bool sdrVideo =
      m_dvMenusSdr && m_dvMenusSdrDrawn == m_dvMenusSdrPass && m_dvMenusSdrFbo.IsValid();
  const int expand =
      sdrVideo && m_compositeShader->CanExpand() && m_compositeShader->IsPQ() ? m_dvMenusSdrExpand : 0;
  // ... where its curve starts and how much of its rise it gives (videoscreen.hadesdvbrighterstart and
  // videoscreen.hadesdvbrighteramount, read with it)
  const int start = expand ? m_dvMenusSdrStart : 0, held = expand ? m_dvMenusSdrHeld : 0;
  const bool newScene = white != m_dvMenusWhite || expand != m_dvMenusExpand || start != m_dvMenusStart ||
                        held != m_dvMenusHeld;
  if (!m_dvBridge->PrepareGraphics(white, newScene, expand, start, held))
  {
    m_dvMenusPrepareFailed = true;
    return false;
  }
  const dvbridge_graphics_range& range = m_dvBridge->GraphicsRangeInUse();
  if (newScene)
  {
    // Hades: (Low-Latency: no metadata; the display shows the GUI as it is sent)
    if (range.white && m_dvBridge->LowLatency())
      CLog::Log(LOGINFO,
                "DVBridge: the menus go out in Dolby Vision Low-Latency with the GUI's white at {:.1f} "
                "cd/m2 ({} % of 203) and the tone curve {}; no metadata: the display shows them as they "
                "are sent, within the peak of its Low-Latency target ({:.0f} cd/m2)",
                2.03 * white, white, CGuiCompositeShaderGLES::CurveName(m_compositeShader->GetGamma()),
                m_dvBridge->LowLatencyPeak());
    else if (range.white)
      CLog::Log(LOGINFO,
                "DVBridge: the menus go out in Dolby Vision with the GUI's white at {:.1f} cd/m2 "
                "({} % of 203) and the tone curve {}; metadata: the source display {} to {} and "
                "level 1 {}, {}, {} (minimum, maximum, average; 12-bit PQ codes), level 5 the "
                "whole raster, no trims",
                2.03 * white, white,
                CGuiCompositeShaderGLES::CurveName(m_compositeShader->GetGamma()), range.source_min,
                range.source_max, range.min, range.max, range.avg);
    if (expand && range.top)
      CLog::Log(LOGINFO,
                "DVBridge: the SDR video under the menus is expanded to HDR (SDR videos expanded to HDR, "
                "{}{}, not the most faithful): its white, {:.1f} cd/m2, goes to {:.1f} cd/m2 and its luma "
                "above {:.1f} cd/m2 goes up on the curve of brighter than mastered (12-bit PQ codes {}, {}, "
                "{}); the GUI over it is not; {}",
                expand == DVBRIDGE_BRIGHTER_MIDTONES ? "highlights and mid-tones" : "highlights",
                DVBrighterShapeText(start, held),
                UTILS::PqLevelToNits(range.white), UTILS::PqLevelToNits(range.top),
                UTILS::PqLevelToNits(range.knee), range.knee, range.white, range.top,
                m_dvBridge->LowLatency()
                    ? "in Low-Latency, its top within the peak of the display's Low-Latency target, "
                      "which shows it as it is sent"
                    : "the metadata above describe that picture");
    else if (expand)
      CLog::Log(LOGINFO,
                "DVBridge: the SDR video under the menus is not expanded to HDR (SDR videos expanded to "
                "HDR): {}",
                m_dvBridge->GraphicsExpandRefused() ? m_dvBridge->GraphicsExpandRefused()
                                                    : "the metadata of the expanded picture could not be made");
  }
  m_dvMenusWhite = white;
  m_dvMenusExpand = expand;
  m_dvMenusStart = start;
  m_dvMenusHeld = held;
  m_dvMenusSdrExpanded = sdrVideo && range.top != 0;
  m_dvFrame = true;
  // Hades: ... with the SDR video that goes out with them under the GUI, drawn in this pass
  // (videoscreen.hadesdvsdrvideo), expanded by the curve of its metadata where they are of an expanded picture
  if (sdrVideo)
    DVMenusDrawSdrVideo(range.top ? &range : nullptr);
  return true;
}

void CWinSystemGbmGLESContext::PresentDVMenus(bool rendered)
{
  m_dvDrawnOver = false;
  if (!rendered)
  {
    // Nothing new was drawn: the display keeps the last frame, metadata and all. (A frame that was prepared
    // for a GUI that did not draw is dropped.)
    if (m_dvFrame && m_dvBridge)
      m_dvBridge->Presented(false);
    m_dvFrame = false;
    m_dvMenusPrepareFailed = false;
    KODI::TIME::Sleep(10ms);
    return;
  }
  // a GUI that drew nothing over the black (CompositeGui() prepared no frame): a black frame of the menus
  if (m_dvMenusTarget && !m_dvFrame && !m_dvMenusPrepareFailed)
    DVMenusPrepare();
  if (!m_dvMenusTarget || !m_dvFrame || !m_dvBridge)
  {
    m_dvFrame = false;
    DVMenusEnd(!m_dvMenusTarget ? "the GUI could not be drawn for them (no GUI target)"
                                : "a frame of them could not be prepared (the line above says why)",
               true);
    m_dvMenusPrepareFailed = false;
    return;
  }
  const auto presentStart = std::chrono::steady_clock::now();
  bool presented = false;
  bool plainFrame = false;
  // EGL's window framebuffer has a bottom-left origin; the transport is indexed from the top left (as for
  // the frames of a video)
  if (m_dvBridge->Pack(0, m_nWidth, m_nHeight, true, CDVBridgeGLES::Cover::NONE))
  {
    // the way that waits: the GPU work of the frame finished, then a commit that waits for its flip
    const bool swapped = SwapOutputBuffers();
    if (swapped)
    {
      glFinish();
      DVFlip flip;
      const auto atomic = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
      plainFrame = m_outputHandover.TransportOn() && atomic && !atomic->HasPendingRequest();
      // the frame that sets up the transport is a full modeset, told as a change of mode; a change of mode
      // that was held (a move into another mode, CDVModeMove) is told with the commit that makes it
      if (!m_outputHandover.TransportOn())
        m_modeAnnounce.Modeset();
      AnnounceHeldModeChange(true);
      presented = FlipDVBridgePage(m_outputHandover, false, &flip);
      if (presented)
        m_dvMovePending = false;
      HeldModeChangeCommitted(presented, true);
    }
  }
  m_dvBridge->Presented(presented);
  m_dvFrame = false;
  m_dvMenusPrepareFailed = false;
  const double presentMs =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - presentStart).count();
  if (!presented)
  {
    DVMenusEnd("a frame of them could not be packed or was refused by the driver", true);
    return;
  }
  // their frames reach the display (CDVPresentStall), as those of a video must
  if (m_dvPresentStall.Presented(plainFrame, presentMs, false) == CDVPresentStall::Verdict::GIVE_UP)
  {
    DVMenusEnd("their frames do not reach the display (their flips do not come)", true);
    return;
  }
  m_dvMenusFrames++;
  if (!m_dvMenusShown)
  {
    m_dvMenusShown = true;
    m_dvMenusShownAt = std::chrono::steady_clock::now();
    CLog::Log(LOGINFO, "DVBridge: the first frame of the menus in Dolby Vision went out ({:.0f} ms)",
              presentMs);
  }
}

bool CWinSystemGbmGLESContext::DVMenusAfterVideo()
{
  const auto s = DVMenusState(false);
  CDVMenus::After a;
  a.setting = s.setting;
  a.nativeOff = s.nativeOff;
  a.asleep = s.asleep;
  a.regions = s.regions;
  a.refused = s.refused; // (Hades: the video's signal, which they hold the output in)
  // Hades: in the signal of the video, where it is the one that the menus go out in now (Low-Latency: with a
  // target that can be used for them)
  a.signal = !m_outputHandover.HeldHdr10Tunnel() && HeldSignalIsNow() &&
             (!m_outputHandover.HeldLowLatency() || DVMenusLowLatencyMapping(nullptr));
  a.live = m_outputHandover.TransportOn() && m_dvSignalling;
  // (Hades: at 3840x2160, which is what a window of that size holds the output in)
  a.window = m_nWidth == DVBRIDGE::TRANSPORT_WIDTH && m_nHeight == DVBRIDGE::TRANSPORT_HEIGHT &&
             m_renderableType == EGL_OPENGL_ES3_BIT && !s.stereo;
  // the mode that Kodi goes back to, where it sets one (else the mode of the video stays, which carries the
  // transport); a change to it then moves the transport with the menus (DVModeMoves())
  RESOLUTION_INFO target;
  a.modeAfter = !ModeAfterVideo(target) ||
                (target.iScreenWidth == DVBRIDGE::TRANSPORT_WIDTH &&
                 target.iScreenHeight == DVBRIDGE::TRANSPORT_HEIGHT && DVTransportModeOf(target));
  a.hotplug = !DVMenusDisplayLooked();
  const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now().time_since_epoch())
                         .count();
  if (!CDVMenus::AfterVideo(a, m_dvMenusPolicy.Waiting(nowMs)))
    return false;
  // Hades: in Low-Latency, their own mapping again, as DVMenusBegin() takes it, not the video's: the peak that
  // their GUI's white and an SDR video under them go up to, as the settings say now
  if (m_outputHandover.HeldLowLatency() && !DVMenusTakeLowLatencyMapping())
  {
    CLog::Log(LOGWARNING, "DVBridge: the video ended; the menus do not go on in Dolby Vision Low-Latency: "
                          "the bridge did not take their Low-Latency mapping");
    return false;
  }
  // What ends with the video's native output, as EndDVBridge() ends it; the transport stays for the menus
  m_dvEndDeferred = false;
  m_dvHandOver = false;
  m_dvFrame = false;
  m_dvMeasureRestart = true;
  m_dvFillRestart = true; // (Hades)
  m_dvShown = {};
  m_dvPrepared = {};
  m_dvRepeat = false;
  m_dvVerifyPending = false;
  m_dvVerifyShownCopied = false;
  m_dvFailedFrames = 0;
  m_dvRefusedRun.Reset();
  m_dvShownTime = {};
  m_dvLastShownPts = DVD_NOPTS_VALUE;
  m_dvWorked = false;
  // (the flip of the video's last frame, when its commit did not wait for it: the menus' first frame waits
  // for it as a commit that waits would)
  WaitDVBridgeFlip();
  DVNativeOutputEnds(false);
  // what Kodi asks of the output meanwhile (the renderer that goes clears the HDR metadata and the
  // colorimetry) goes back after the restoration that ends the menus, as after a restoration that waited
  m_dvRestoreRequeue = true;
  m_dvFromMenus = false;
  m_dvMenus = true;
  m_dvMenusShown = false;
  m_dvMenusFrames = 0;
  m_dvMenusWhite = 0;
  m_dvMenusPrepareFailed = false;
  m_dvMenusHotplugs = DVMenusHotplugs();
  if (auto* gui = CServiceBroker::GetGUI())
    gui->GetWindowManager().MarkDirty();
  CLog::Log(LOGINFO, "DVBridge: the video ended; the menus go on in Dolby Vision, and the TV keeps its "
                     "picture mode");
  return true;
}

void CWinSystemGbmGLESContext::DVMenusHandToVideo()
{
  m_dvMenus = false;
  m_dvMenusSdr = false;
  m_dvMenusSdrOpen = false;
  m_dvMenusSdrAsked = false;
  m_dvFrame = false;
  m_dvMenusPrepareFailed = false;
  m_dvFromMenus = true;
  m_dvMenusVideo = 1;
  // what native output sets up for itself when it starts, for the video's (BeginDVBridge(), which the renderer
  // calls next, finds the output captured)
  DVNativeOutputBegins();
  // (Hades: into PQ, never as the SDR of BT.2020 or DCI-P3 of another video)
  if (!m_guiCompositing || !m_compositeShader || m_compositeSdrWide)
  {
    m_compositeShader.reset();
    SetGuiCompositing(AVCOL_TRC_SMPTE2084);
  }
  CLog::Log(LOGINFO,
            "DVBridge: the video takes native Dolby Vision output over from the menus ({} frames of them "
            "sent): the TV keeps its picture mode{}",
            m_dvMenusFrames,
            m_dvMovePending ? ", and the next frame carries the change of mode" : "");
}

DVBRIDGE::SdrAction DVBRIDGE::SdrPanelAction(unsigned int video)
{
  if (!g_dvStreamSdr || g_dvStreamStereo || !video || video != VideoNumber())
    return SdrAction::NONE;
  const auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  const auto action = window ? window->SdrPanelAction(video) : SdrAction::NONE;
  if (action == SdrAction::NONE)
    return action;
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  return player && player->IsPlayingVideo() ? action : SdrAction::NONE;
}

bool DVBRIDGE::RequestSdrAction(unsigned int video, SdrAction action)
{
  auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  return window && action != SdrAction::NONE && SdrPanelAction(video) == action &&
         window->RequestSdrAction(video, action);
}

bool CWinSystemGbmGLESContext::RequestSdrAction(unsigned int video, DVBRIDGE::SdrAction action)
{
  if (!m_sdrSelection.Request(video, action))
    return false;
  // The same reconfiguration fence as after a display restoration. No new
  // reads on the frame path. The UI never operates on the output itself.
  ++m_dvOutputRestores;
  return true;
}

bool CWinSystemGbmGLESContext::CanSelectSdrDV(unsigned int video)
{
  if (!m_sdrSelection.Seen() || !video || video != DVBRIDGE::VideoNumber() ||
      !g_dvStreamSdr || g_dvStreamStereo || m_dvMenus || m_hdr10Menus || m_sdrMenus ||
      m_dvMenusKeep.Armed() || m_dvMenusKeep.Asking() || m_dvMenusPolicy.Failures())
    return false;
  const auto signal = NativeDVSignal();
  const int bit = signal == DV_DISPLAY::Signal::LOW_LATENCY ? CDVMenusKeep::LOW_LATENCY
                  : signal == DV_DISPLAY::Signal::HDMI14B   ? CDVMenusKeep::HDMI14B
                                                            : CDVMenusKeep::STANDARD;
  return m_sdrSelection.SeenHere(bit, DVMenusHotplugs()) &&
         CDVMenusKeep::Kept(DVMenusKeptMask(), bit) &&
         CDVMenus::Start(DVMenusState(true, true), false) == CDVMenus::Why::NONE;
}

void CWinSystemGbmGLESContext::PrepareSdrAction(const VideoPicture& picture)
{
  using DVBRIDGE::SdrAction;
  const auto video = picture.doviVideo;
  const auto action = m_sdrSelection.Take(video);
  if (m_sdrSelection.Carrying() &&
      (!m_sdrSelection.Carries(video) || video != DVBRIDGE::VideoNumber()))
  {
    m_sdrSelection.Carry(0);
    m_dvMenusSdrOpen = m_dvMenus && DVMenusSdrSetting();
  }
  if (action == SdrAction::NONE || !video || video != DVBRIDGE::VideoNumber())
    return;
  if (action == SdrAction::TO_SDR)
  {
    m_sdrSelection.Carry(0);
    m_dvMenusSdrOpen = false;
    return;
  }
  if (!(picture.iFlags & DVP_FLAG_INTERLACED) && DVMenusSdrPicture(picture) &&
      CanSelectSdrDV(video) && SupportsNativeDVOutput() &&
      video == DVBRIDGE::VideoNumber() && DVMenusBegin())
  {
    if (m_sdrSelection.SeenHere(DVMenusHeldSignalBit(), DVMenusHotplugs()) &&
        DVMenusDisplayLooked() && HeldSignalIsNow() && video == DVBRIDGE::VideoNumber())
    {
      m_sdrSelection.Carry(video);
      m_dvMenusSdrOpen = true;
      return;
    }
    DVMenusEnd("the display changed during the SDR output selection", false);
  }
  m_sdrSelection.Forget();
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning, "Dolby Vision",
                                         CGUIUtils::GetHadesString(64585, 64585));
}

void CWinSystemGbmGLESContext::OfferSdrAction(const VideoPicture& picture, bool carried)
{
  using DVBRIDGE::SdrAction;
  if (!carried)
    m_sdrSelection.Carry(0);
  const auto video = picture.doviVideo;
  if (!video || !g_dvStreamSdr || video != DVBRIDGE::VideoNumber())
    return;
  if (carried)
    m_sdrSelection.Offer(video, SdrAction::TO_SDR);
  else if (m_sdrSelection.Seen() && !(picture.iFlags & DVP_FLAG_INTERLACED) && DVMenusSdrPicture(picture))
    m_sdrSelection.Review(video);
}

bool CWinSystemGbmGLESContext::SdrInDVMenus(const VideoPicture& picture) const
{
  // (the signal for this video: the settings of Low-Latency and of the HDMI 1.4b signalling are read again when a
  // video starts, DVNewVideo(); where they choose another one than the menus hold the output in, the video ends
  // the menus and goes out in SDR)
  return m_dvMenusSdrOpen && HeldSignalIsNow() && DVMenusSdrPicture(picture);
}

bool CWinSystemGbmGLESContext::DVMenusSdrPicture(const VideoPicture& picture) const
{
  CDVMenus::Sdr v;
  v.open = v.signal = true;
  v.sdr = picture.hdrType == StreamHdrType::HDR_TYPE_NONE &&
          picture.color_transfer != AVCOL_TRC_SMPTE2084 &&
          picture.color_transfer != AVCOL_TRC_ARIB_STD_B67 && !DVBridgeRequested(&picture);
  v.primaries = picture.color_primaries != AVCOL_PRI_BT2020;
  v.mono = !KODI::UTILS::STEREO3D::IsStereo(picture.stereoMode);
  return CDVMenus::SdrPicture(v);
}

void CWinSystemGbmGLESContext::DVMenusCarrySdr(const VideoPicture& picture)
{
  m_dvMenusSdr = true;
  m_dvMenusSdrFboFailed = false;
  // Hades: ... expanded to HDR (videoscreen.hadesdvsdrexpand), as the setting is now, for the whole video
  {
    const auto settings = SettingsNow();
    const int mode = settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVSDREXPAND)
                         ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVSDREXPAND)
                         : 0;
    m_dvMenusSdrExpand = mode == DVBRIDGE_BRIGHTER_HIGHLIGHTS || mode == DVBRIDGE_BRIGHTER_MIDTONES ? mode : 0;
    // ... where it starts and how much of its rise it gives (0, 0 at their defaults: the curve as before)
    DVBrighterShape(settings, DVBRIDGE::VideoNumber(), m_dvMenusSdrStart, m_dvMenusSdrHeld);
  }
  // what Kodi asks of the output meanwhile (the renderer sets up the colorimetry and the HDR signalling of its
  // SDR picture) goes back after the restoration that ends the menus, as after a native video
  m_dvRestoreRequeue = true;
  const int white = m_compositeShader ? m_compositeShader->GetReferenceWhite() : 0;
  CLog::Log(LOGINFO,
            "DVBridge: this SDR video ({}x{}) goes out in Dolby Vision with the menus (SDR videos in Dolby "
            "Vision too): drawn under their GUI at 10 bits a component and converted as the GUI is, its white "
            "at the GUI's ({:.1f} cd/m2, tone curve {}), with their static metadata; the TV keeps its picture "
            "mode, and the brightness does not change when the GUI is opened over it. The upscalers and the 3D "
            "LUT of the display are not used for it",
            picture.iWidth, picture.iHeight, 2.03 * white,
            m_compositeShader ? CGuiCompositeShaderGLES::CurveName(m_compositeShader->GetGamma()) : "-");
}

bool CWinSystemGbmGLESContext::BeginDVMenusSdrVideo()
{
  return m_dvMenus && m_dvMenusSdr &&
         BindSdrVideoFbo("under the menus in Dolby Vision: they end, and it goes out in SDR");
}

bool CWinSystemGbmGLESContext::BindSdrVideoFbo(const char* whose)
{
  if (m_dvMenusSdrBound || m_dvMenusSdrFboFailed)
    return false;
  GLint previous = 0;
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous);
  if (!m_dvMenusSdrFbo.IsValid() || m_dvMenusSdrFboWidth != m_nWidth ||
      m_dvMenusSdrFboHeight != m_nHeight)
  {
    m_dvMenusSdrFbo.Cleanup();
    // (GL_RGB10_A2: renderable in OpenGL ES 3.0 without an extension; the menus need OpenGL ES 3)
    if (!m_dvMenusSdrFbo.Initialize() ||
        !m_dvMenusSdrFbo.CreateAndBindToTexture(GL_TEXTURE_2D, m_nWidth, m_nHeight, GL_RGB10_A2,
                                                GL_UNSIGNED_INT_2_10_10_10_REV))
    {
      m_dvMenusSdrFbo.Cleanup();
      m_dvMenusSdrFboFailed = true;
      glBindFramebuffer(GL_FRAMEBUFFER, previous);
      CLog::Log(LOGWARNING, "DVBridge: no framebuffer of 10 bits ({}x{}) could be made for the SDR video {}",
                m_nWidth, m_nHeight, whose);
      return false;
    }
    m_dvMenusSdrFboWidth = m_nWidth;
    m_dvMenusSdrFboHeight = m_nHeight;
    m_dvMenusSdrCleared = 0;
  }
  if (!m_dvMenusSdrFbo.BeginRender())
  {
    glBindFramebuffer(GL_FRAMEBUFFER, previous);
    return false;
  }
  m_dvMenusSdrPrevious = previous;
  m_dvMenusSdrBound = true;
  // once in a pass of the GUI, all of it, whatever box the scissor test has (the video in a window draws into its
  // own place only: the rest is black, under the GUI)
  if (m_dvMenusSdrCleared != m_dvMenusSdrPass)
  {
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_SCISSOR_TEST);
    ClearWhole(m_nWidth, m_nHeight, 0.0f, 0.0f, 0.0f, 0.0f);
    if (scissor)
      glEnable(GL_SCISSOR_TEST);
    m_dvMenusSdrCleared = m_dvMenusSdrPass;
  }
  m_dvMenusSdrDrawn = m_dvMenusSdrPass;
  return true;
}

void CWinSystemGbmGLESContext::EndDVMenusSdrVideo()
{
  if (std::exchange(m_dvMenusSdrBound, false))
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(m_dvMenusSdrPrevious));
}

void CWinSystemGbmGLESContext::DVMenusDrawSdrVideo(const dvbridge_graphics_range* expand)
{
  // (into the logical orientation of the picture of the bridge, its first row the top: CompositeGui())
  if (const auto target = m_dvBridge ? m_dvBridge->GetPQFramebuffer() : 0)
    DrawSdrVideoInto(target, DVBRIDGE::TRANSPORT_WIDTH, DVBRIDGE::TRANSPORT_HEIGHT, true, expand);
}

void CWinSystemGbmGLESContext::DrawSdrVideoInto(
    GLuint target, int width, int height, bool topFirst, const dvbridge_graphics_range* expand)
{
  if (!m_compositeShader)
    return;
  GLint previousFramebuffer = 0;
  GLint previousViewport[4]{};
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer);
  glGetIntegerv(GL_VIEWPORT, previousViewport);
  const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
  const GLboolean blend = glIsEnabled(GL_BLEND);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_BLEND);
  glBindFramebuffer(GL_FRAMEBUFFER, target);
  glViewport(0, 0, width, height);
  // the colour of the picture only: its alpha stays that of a pixel that nothing is drawn over (2, as
  // dvbridge_render_graphics() clears it), and the GUI is composited over it as over the black (CompositeGui()). The
  // window's alpha is that of the picture, as an HDR video that its renderer draws there leaves it
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, topFirst ? GL_FALSE : GL_TRUE);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, m_dvMenusSdrFbo.Texture());
  // the same conversion as the GUI's, into the same orientation (CompositeGui())
  const float w = static_cast<float>(m_dvMenusSdrFboWidth);
  const float h = static_cast<float>(m_dvMenusSdrFboHeight);
  const float down = topFirst ? 1.0f : -1.0f;
  GLfloat proj[16] = {2.0f / w, 0, 0, 0, 0, down * 2.0f / h, 0, 0, 0, 0, -1, 0, -1.0f, -down, 0, 1};
  m_compositeShader->SetProjection(proj);
  // Hades: ... expanded to HDR by the curve that its metadata describe (videoscreen.hadesdvsdrexpand); the GUI
  // composited after it never is
  if (expand)
    m_compositeShader->SetExpansion(expand->knee, expand->white, expand->top);
  m_compositeShader->Enable();
  const GLint posLoc = m_compositeShader->GetPosLoc();
  const GLint texLoc = m_compositeShader->GetTexLoc();
  GLfloat vert[4][2] = {{0, 0}, {w, 0}, {w, h}, {0, h}};
  GLfloat tex[4][2] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};
  GLubyte idx[4] = {0, 1, 3, 2};
  glVertexAttribPointer(posLoc, 2, GL_FLOAT, GL_FALSE, 0, vert);
  glVertexAttribPointer(texLoc, 2, GL_FLOAT, GL_FALSE, 0, tex);
  glEnableVertexAttribArray(posLoc);
  glEnableVertexAttribArray(texLoc);
  glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, idx);
  glDisableVertexAttribArray(posLoc);
  glDisableVertexAttribArray(texLoc);
  m_compositeShader->Disable();
  m_compositeShader->ClearExpansion();
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previousFramebuffer));
  glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
  if (scissor)
    glEnable(GL_SCISSOR_TEST);
  if (blend)
    glEnable(GL_BLEND);
}

void CWinSystemGbmGLESContext::DVMenusReleaseSdrFbo()
{
  m_dvMenusSdrFbo.Cleanup();
  m_dvMenusSdrFboWidth = 0;
  m_dvMenusSdrFboHeight = 0;
  m_dvMenusSdrCleared = 0;
  m_dvMenusSdrDrawn = 0;
}

// Hades: HDR10 for the menus (videoscreen.hadeshdr10menus; CHdr10Menus): while no video plays, the GUI composed into
// PQ over black, as over an HDR video, and the display told HDR10 with static metadata of their own; a video that goes
// out in HDR10 takes the output from them, and gives it back at its end, with the TV in its picture mode
namespace
{
bool Hdr10MenusSetting()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  return BoolSetting(settings, CHdr10Menus::SETTING, false);
}

// "Play HDR videos as SDR" as it is now, for an HDR10 picture (the window system reads it again with each video,
// HdrAsSdr(): a video then decides by what it says)
bool Hdr10MenusAsSdrSetting()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  const int setting = settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESHDRASSDR)
                          ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESHDRASSDR)
                          : static_cast<int>(DVBRIDGE::HdrAsSdr::NEVER);
  return DVBRIDGE::HdrAsSdrFor(setting, false, true, false);
}

// the picture whose HDR signalling and colorimetry the display is told for them: PQ in BT.2020, with the static
// metadata of CHdr10Menus::MetadataOf() (in the units that SetHDR() converts them from)
void Hdr10PictureOf(VideoPicture& picture, const CHdr10Menus::Metadata& m, int width, int height)
{
  picture.color_transfer = AVCOL_TRC_SMPTE2084;
  picture.color_primaries = AVCOL_PRI_BT2020;
  picture.m_originalColorPrimaries = AVCOL_PRI_BT2020;
  picture.color_space = AVCOL_SPC_BT2020_NCL;
  picture.colorBits = 10;
  picture.hdrType = StreamHdrType::HDR_TYPE_HDR10;
  picture.iWidth = width;
  picture.iHeight = height;
  picture.hasDisplayMetadata = true;
  picture.displayMetadata = {};
  for (size_t i = 0; i < 3; ++i)
  {
    picture.displayMetadata.display_primaries[i][0] = av_make_q(m.primaries[i][0], 50000);
    picture.displayMetadata.display_primaries[i][1] = av_make_q(m.primaries[i][1], 50000);
  }
  picture.displayMetadata.white_point[0] = av_make_q(m.whitePoint[0], 50000);
  picture.displayMetadata.white_point[1] = av_make_q(m.whitePoint[1], 50000);
  picture.displayMetadata.max_luminance = av_make_q(m.maxLuminance, 1);
  picture.displayMetadata.min_luminance = av_make_q(m.minLuminance, 10000);
  picture.displayMetadata.has_primaries = 1;
  picture.displayMetadata.has_luminance = 1;
  picture.hasLightMetadata = true;
  picture.lightMetadata = {};
  picture.lightMetadata.MaxCLL = m.maxCll;
  picture.lightMetadata.MaxFALL = m.maxFall;
}

void Hdr10MenusPicture(VideoPicture& picture, int whitePercent, int width, int height)
{
  Hdr10PictureOf(picture, CHdr10Menus::MetadataOf(whitePercent), width, height);
}
} // namespace

CHdr10Menus::State CWinSystemGbmGLESContext::Hdr10MenusState(bool forStart)
{
  CHdr10Menus::State s;
  s.setting = Hdr10MenusSetting();
  s.hdrOn = IsHDRDisplaySettingEnabled();
  s.asSdr = Hdr10MenusAsSdrSetting();
  // (Dolby Vision for the menus comes first: it holds the output, it can go out, or it cannot for now only)
  s.dolbyVision = m_dvMenus || !m_dvMenusLetHdr10;
  const auto now = std::chrono::steady_clock::now();
  s.asleep = m_displayAsleep ||
             (m_wokeAt != std::chrono::steady_clock::time_point{} && now - m_wokeAt < DV_MENUS_AFTER_WAKE);
  s.stereo = GetGfxContext().GetStereoMode() != RenderStereoMode::OFF;
  s.regions = DVMenusPartialRedraws();
  if (!forStart)
    return s;
  const auto& components = CServiceBroker::GetAppComponents();
  const auto player = components.GetComponent<CApplicationPlayer>();
  s.video = (player && (player->IsPlayingVideo() || player->IsPlayingGame())) || m_videoOutputUp ||
            m_dvRendererNative || g_modeChangeOutput != 0;
  // (what is left of a video on the output: HDR signalling, HDR10+, a change of mode held, native output, the
  // composite of its GUI, an output that a flip which did not come turned off: OutputMoveBlocked(); and a look at
  // the modes of the display that is due, which their composite would stand in the way of)
  s.busy = OutputMoveBlocked() || m_outputHandover.HoldsOutput() || m_dvMenus || ModesLookDue() ||
           DisplaySwitching();
  s.settled = now - m_hdr10MenusHotplugAt >= std::chrono::milliseconds(CHdr10Menus::SETTLE_MS);
  s.display = Hdr10MenusDisplay();
  return s;
}

bool CWinSystemGbmGLESContext::Hdr10MenusDisplay()
{
  // (the connector takes HDR_OUTPUT_METADATA and the display declares static metadata of type 1, as Kodi's HDR
  // output asks, IsHDRDisplay(); and PQ among its transfer functions)
  const auto info = ShownDisplayInfo();
  return IsHDRDisplay() && info && info->SupportsEOTF(KODI::UTILS::Eotf::PQ);
}

// The settings are sampled with the HDR10 menu policy, at most twice a second. Only the
// optional wide menu needs checks while drawing. A video always sets up its own composite.
// The connector can confirm its signaling. Only the viewer can confirm the colors.
// Use the same delay, timeout and default answer as the other menu signals.
void CWinSystemGbmGLESContext::SdrMenusKeepStep()
{
  if (m_sdrMenusShownAt == std::chrono::steady_clock::time_point{} || m_sdrMenusKeep.Asking())
    return;
  using namespace std::chrono;
  const auto now = steady_clock::now();
  const auto ms = duration_cast<milliseconds>(now.time_since_epoch()).count();
  m_sdrMenusKeep.Observe(true, ms);
  if (!m_sdrMenusKeep.Armed())
    return;
  const auto gui = CServiceBroker::GetGUI();
  const auto dialog = gui ? gui->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO)
                          : nullptr;
  CDVMenusKeep::Input in;
  in.setting = true;
  in.live = true;
  in.liveForMs = duration_cast<milliseconds>(now - m_sdrMenusShownAt).count();
  in.nowMs = ms;
  const auto messenger = CServiceBroker::GetAppMessenger();
  in.canShow = messenger && gui && gui->GetSkinInfo() && dialog && !dialog->IsDialogRunning() &&
               !gui->GetWindowManager().HasModalDialog(true) && !g_application.IsStopping();
  const auto step = m_sdrMenusKeep.Next(in);
  if (step == CDVMenusKeep::Step::REVERT_NOT_SHOWN || step == CDVMenusKeep::Step::DROP_LATE)
    return SdrMenusRevert();
  if (step != CDVMenusKeep::Step::ASK)
    return;

  // Never block the render pass. Reacquire the window system when the question can run.
  using Call = KODI::MESSAGING::ThreadMessageCallback;
  auto* call = new Call{};
  call->userptr = call;
  call->discard = [](void* data) { delete static_cast<Call*>(data); };
  call->callback = [](void* data)
  {
    std::unique_ptr<Call> owned(static_cast<Call*>(data));
    if (auto* gbm = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem()))
      gbm->SdrMenusAskKeep();
  };
  messenger->PostMsg(TMSG_CALLBACK, -1, -1, call);
}

void CWinSystemGbmGLESContext::SdrMenusAskKeep()
{
  if (!m_sdrMenusKeep.Asking())
    return;
  const auto getDialog = []() -> CGUIDialogYesNo*
  {
    auto* gui = CServiceBroker::GetGUI();
    return gui && gui->GetSkinInfo() ? gui->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO)
                                     : nullptr;
  };
  auto* dialog = getDialog();
  if (!m_sdrMenus || m_sdrMenusShownAt == std::chrono::steady_clock::time_point{} ||
      !dialog || dialog->IsDialogRunning() || g_application.IsStopping() ||
      CServiceBroker::GetGUI()->GetWindowManager().HasModalDialog(true))
  {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    m_sdrMenusKeep.NotAsked(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
    return;
  }
  const auto first = m_sdrMenusShownAt;
  const auto heading = CGUIUtils::GetHadesString(64564, 64564);
  std::string text = CGUIUtils::GetHadesString(64581, 64581);
  StringUtils::Replace(text, "{0}", std::to_string(CDVMenusKeep::ASK_SECONDS));
  std::string lastHeading, lastText;
  dialog->Reset();
  const auto count = dialog->GetClosed(lastHeading, lastText);
  bool closed = false;
  const bool yes = CGUIDialogYesNo::ShowAndGetInput(CVariant{heading}, CVariant{text}, closed,
                                                     CVariant{106}, CVariant{107},
                                                     CDVMenusKeep::ASK_SECONDS * 1000);
  if (g_application.IsStopping() || !m_sdrMenusKeep.Asking())
    return;
  const bool accepted = yes && !closed && m_sdrMenus && first == m_sdrMenusShownAt &&
                        m_sdrMenusHotplugs == DVMenusHotplugs() && getDialog() == dialog &&
                        !dialog->IsDialogRunning() && !dialog->IsAutoClosed() && !dialog->IsDeclined() &&
                        dialog->GetClosed(lastHeading, lastText) == count + 1 &&
                        lastHeading == heading && lastText == text;
  if (m_sdrMenusKeep.Answered(accepted, BoolSetting(SettingsNow(), "videoscreen.hadessdrmenus", false)))
    SdrMenusRevert();
}

void CWinSystemGbmGLESContext::SdrMenusRevert()
{
  SdrMenusEnd();
  m_sdrMenusKeep.Observe(false, 0);
  const auto settings = SettingsNow();
  if (!settings || !settings->SetBool("videoscreen.hadessdrmenus", false) || !settings->Save())
    CLog::Log(LOGWARNING, "SDR menus: could not save the return to BT.709");
}

void CWinSystemGbmGLESContext::SdrMenusTry(unsigned int hotplugs)
{
  if (!m_sdrMenus && (m_videoOutputUp || m_dvRendererNative || m_dvMenus || m_hdr10MenusVideoHdr))
    return;
  if (!BoolSetting(SettingsNow(), "videoscreen.hadessdrmenus", false))
  {
    m_sdrMenusKeep.Observe(false, 0);
    m_sdrMenusKeep.Abandon();
    m_sdrMenusFailed.reset();
    SdrMenusEnd();
    return;
  }
  if (DVMenusSetting())
  {
    SdrMenusEnd();
    return;
  }
  if (m_sdrMenus)
    return SdrMenusKeepStep();
  if (m_sdrMenusFailed == hotplugs || m_hdr10Menus || m_displayAsleep || OutputMoveBlocked() ||
      DisplaySwitching() || ModesLookDue() || DisplayDisconnected() || DVMenusPartialRedraws() ||
      GetGfxContext().GetStereoMode() != RenderStereoMode::OFF)
    return;
  const auto now = std::chrono::steady_clock::now();
  if (now - m_hdr10MenusHotplugAt < std::chrono::milliseconds(CHdr10Menus::SETTLE_MS) ||
      (m_wokeAt != std::chrono::steady_clock::time_point{} && now - m_wokeAt < DV_MENUS_AFTER_WAKE))
    return;
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (!player || player->IsPlayingVideo() || player->IsPlayingGame())
    return;

  // A test override for video must never force the UI into an unsupported signal.
  namespace WIDE = KODI::UTILS::SDRWIDE;
  auto facts = SdrWideFacts(true, static_cast<int>(WIDE::Container::BT2020));
  facts.test = false;
  const auto why = WIDE::Check(facts);
  if (why != WIDE::Why::NONE)
  {
    m_sdrMenusFailed = hotplugs;
    CLog::Log(LOGINFO, "SDR menus stay in BT.709: {}", WIDE::Text(why, true));
    return;
  }
  if (!SetGuiCompositing(CGuiCompositeShaderGLES::SDR_BT2020))
  {
    m_sdrMenusFailed = hotplugs;
    return;
  }
  m_sdrMenusHotplugs = hotplugs;
  m_sdrMenusFirst = true;
  m_sdrMenus = true;
  VideoPicture signal{};
  signal.color_space = AVCOL_SPC_BT2020_NCL;
  signal.iWidth = m_nWidth;
  signal.iHeight = m_nHeight;
  CWinSystemGbm::SetColorimetry(&signal);
  SetSdrSignal(true);
  if (auto* gui = CServiceBroker::GetGUI())
    gui->GetWindowManager().MarkDirty();
}

void CWinSystemGbmGLESContext::SdrMenusCheck()
{
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (DVMenusHotplugs() != m_sdrMenusHotplugs || m_displayAsleep || DisplayDisconnected() ||
      GetGfxContext().GetStereoMode() != RenderStereoMode::OFF || m_videoOutputUp ||
      (player && (player->IsPlayingVideo() || player->IsPlayingGame())))
  {
    SdrMenusEnd();
    return;
  }
  if (!m_guiCompositing || !m_compositeSdrWide)
    return SdrMenusEnd(true);
  // One read after the first rendered frame. Never sample DRM on the playback path.
  if (std::exchange(m_sdrMenusCheck, false))
  {
    auto* port = m_DRM ? m_DRM->GetConnector() : nullptr;
    const auto expected = port ? port->GetPropertyEnumValue("Colorspace", "BT2020_RGB")
                               : std::nullopt;
    if (!expected || port->ReadPropertyValue("Colorspace") != expected)
      return SdrMenusEnd(true);
    m_sdrMenusShownAt = std::chrono::steady_clock::now();
    CLog::Log(LOGINFO, "SDR menus: converted BT.709 to BT.2020, connector reports BT2020_RGB");
  }
}

void CWinSystemGbmGLESContext::SdrMenusEnd(bool failed)
{
  if (!std::exchange(m_sdrMenus, false))
    return;
  if (failed)
  {
    m_sdrMenusFailed = m_sdrMenusHotplugs;
    CLog::Log(LOGWARNING, "SDR menus: cannot compose or signal BT.2020, restoring BT.709");
  }
  m_sdrMenusShownAt = {};
  m_sdrMenusCheck = false;
  if (m_compositeSdrWide)
    SetGuiCompositing(0);
  SetSdrSignal(false);
  CWinSystemGbm::SetColorimetry(nullptr);
  if (auto* gui = CServiceBroker::GetGUI())
    gui->GetWindowManager().MarkDirty();
}

void CWinSystemGbmGLESContext::Hdr10MenusUpdate()
{
  // (what the renderer of a video that ended asked of them and did not finish, its SetHDR() without a picture:
  // the composite that it turned off goes, and they start from SDR later)
  if (std::exchange(m_hdr10MenusBackPending, false))
  {
    m_hdr10MenusVideoHdr = false;
    CLog::Log(LOGINFO, "HDR output: the renderer of the video that ended did not take its HDR signalling away: "
                       "the menus do not take the output back in HDR10, and the composite of the GUI ends");
    SetGuiCompositing(0);
  }
  m_hdr10MenusBackColour = false;
  Hdr10MenusKeepStep();
  const auto now = std::chrono::steady_clock::now();
  // (a hot-plug event of the device leaves the display to settle before they start)
  const unsigned int hotplugs = DVMenusHotplugs();
  if (hotplugs != m_hdr10MenusSeenHotplugs)
  {
    m_hdr10MenusSeenHotplugs = hotplugs;
    m_hdr10MenusHotplugAt = now;
  }
  if (m_hdr10Menus)
  {
    const auto& components = CServiceBroker::GetAppComponents();
    const auto player = components.GetComponent<CApplicationPlayer>();
    const auto why = CHdr10Menus::Stays(Hdr10MenusState(false), hotplugs != m_hdr10MenusHotplugs,
                                        player && player->IsPlayingGame());
    if (why != CHdr10Menus::Why::NONE)
      Hdr10MenusEnd(CHdr10Menus::Text(why), false);
    // the white of the GUI changed ("GUI and subtitle brightness in HDR"): their metadata follow it, as the
    // tables of the composite do (BeginGuiComposite())
    else if (GuiWhiteForOutput() != m_hdr10MenusWhite && !Hdr10MenusSignal())
      Hdr10MenusEnd("the display could not be told the HDR10 metadata of the new white of the GUI", true);
    return;
  }
  // (while they are off, asked twice a second at most; nothing at all while the setting is off, which is the
  // default, but that turning it off and on again forgives what failed)
  if (now - m_hdr10MenusAsked < std::chrono::milliseconds(500))
    return;
  m_hdr10MenusAsked = now;
  if (!Hdr10MenusSetting())
  {
    if (m_hdr10MenusPolicy.Failures())
      m_hdr10MenusPolicy.Forgive();
    m_hdr10MenusPolicy.TellAgain();
    SdrMenusTry(hotplugs);
    return;
  }
  SdrMenusEnd();
  const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
  const auto why = CHdr10Menus::Start(Hdr10MenusState(true), m_hdr10MenusPolicy.Waiting(nowMs));
  if (why == CHdr10Menus::Why::NONE)
  {
    if (!Hdr10MenusBegin())
    {
      m_hdr10MenusPolicy.Failed(nowMs);
      m_hdr10MenusPolicy.TellAgain();
      CLog::Log(LOGWARNING,
                "HDR output: the menus could not go out in HDR10 (the display could not be told their HDR "
                "signalling, or the GUI could not be composed into PQ: the line above says why); they stay as "
                "they are, and are tried again later");
    }
    return;
  }
  if (m_hdr10MenusPolicy.Tell(why))
    CLog::Log(CHdr10Menus::Lasts(why) ? LOGINFO : LOGDEBUG, "HDR output: the menus do not go out in HDR10: {}",
              CHdr10Menus::Text(why));
}

bool CWinSystemGbmGLESContext::Hdr10MenusSignal()
{
  const int white = GuiWhiteForOutput();
  VideoPicture picture{};
  Hdr10MenusPicture(picture, white, m_nWidth, m_nHeight);
  CWinSystemGbm::SetColorimetry(&picture);
  // (whether HDR10 goes out as SDR is the setting's for them, CHdr10Menus::State::asSdr: HdrSentAsSdr())
  m_hdr10MenusSignalling = true;
  const bool sent = CWinSystemGbm::SetHDR(&picture);
  m_hdr10MenusSignalling = false;
  if (!sent)
    return false;
  if (white != m_hdr10MenusWhite)
  {
    const CHdr10Menus::Metadata m = CHdr10Menus::MetadataOf(white);
    CLog::Log(LOGINFO,
              "HDR output: the menus in HDR10 tell the display: mastering display of BT.709 primaries and D65, "
              "{} cd/m2 at most and 0.0001 at least, MaxCLL {} and MaxFALL {} cd/m2 (the white of the GUI, {} % "
              "of 203 cd/m2)",
              m.maxLuminance, m.maxCll, m.maxFall, white);
  }
  m_hdr10MenusWhite = white;
  return true;
}

bool CWinSystemGbmGLESContext::Hdr10MenusBegin()
{
  m_hdr10MenusWhite = 0;
  if (!Hdr10MenusSignal())
  {
    // (nothing of theirs stays queued)
    CWinSystemGbm::SetHDR(nullptr);
    CWinSystemGbm::SetColorimetry(nullptr);
    return false;
  }
  if (!SetGuiCompositing(AVCOL_TRC_SMPTE2084))
  {
    CWinSystemGbm::SetHDR(nullptr);
    CWinSystemGbm::SetColorimetry(nullptr);
    m_hdr10MenusWhite = 0;
    return false;
  }
  m_hdr10Menus = true;
  m_hdr10MenusShown = false;
  m_hdr10MenusHotplugs = DVMenusHotplugs();
  m_hdr10MenusPolicy.Tell(CHdr10Menus::Why::NONE);
  // a whole frame now, composed
  if (auto* gui = CServiceBroker::GetGUI())
    gui->GetWindowManager().MarkDirty();
  CLog::Log(LOGINFO, "HDR output: the menus go out in HDR10 from the next frame (HDR10 for the menus is on): the "
                     "GUI composed into PQ in BT.2020, as over an HDR video");
  return true;
}

void CWinSystemGbmGLESContext::Hdr10MenusEnd(const char* why, bool failed)
{
  if (!m_hdr10Menus)
    return;
  m_hdr10Menus = false;
  m_hdr10MenusBackPending = false;
  m_hdr10MenusBackColour = false;
  m_hdr10MenusVideoHdr = false;
  const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now().time_since_epoch())
                         .count();
  if (failed)
    m_hdr10MenusPolicy.Failed(nowMs);
  m_hdr10MenusPolicy.TellAgain();
  CLog::Log(failed ? LOGWARNING : LOGINFO, "HDR output: the menus leave HDR10: {}{}", why,
            failed ? (m_hdr10MenusPolicy.Failures() >= 3
                          ? "; not tried again until the setting is turned off and on, or Kodi starts again"
                          : "; tried again later")
                   : "");
  // the ordinary output: the GUI as it is drawn, no HDR signalling, the colorimetry of the interface
  SetGuiCompositing(0);
  CWinSystemGbm::SetHDR(nullptr);
  CWinSystemGbm::SetColorimetry(nullptr);
  m_hdr10MenusWhite = 0;
  if (auto* gui = CServiceBroker::GetGUI())
    gui->GetWindowManager().MarkDirty();
}

void CWinSystemGbmGLESContext::Hdr10MenusVideoStarts(const VideoPicture& picture)
{
  if (!m_hdr10Menus)
    return;
  const bool pq = picture.color_transfer == AVCOL_TRC_SMPTE2084;
  const bool asSdr = pq && HdrSentAsSdr(picture);
  const bool stereo = KODI::UTILS::STEREO3D::IsStereo(picture.stereoMode);
  if (CHdr10Menus::VideoTakes(pq, asSdr, m_dvRendererNative, stereo))
  {
    // (its renderer sets its own HDR signalling and composite up: SetHDR() tells the display its metadata in
    // place of theirs, without a change of the EOTF)
    m_hdr10Menus = false;
    m_hdr10MenusBackColour = false;
    m_hdr10MenusHanded = true;
    CLog::Log(LOGINFO, "HDR output: an HDR10 video takes the output from the menus in HDR10: the display is told "
                       "its metadata in their place, and the TV keeps its picture mode");
    return;
  }
  Hdr10MenusEnd(!pq                  ? "a video that does not go out in HDR10 starts (SDR or HLG)"
                : m_dvRendererNative ? "a video goes out through native Dolby Vision output"
                : stereo             ? "a 3D video starts"
                                     : "an HDR10 video that is sent as SDR starts",
                false);
}

bool CWinSystemGbmGLESContext::Hdr10MenusAfterVideo()
{
  if (!m_hdr10MenusVideoHdr)
    return false;
  m_hdr10MenusVideoHdr = false;
  const CHdr10Menus::State s = Hdr10MenusState(false);
  CHdr10Menus::After a;
  a.setting = s.setting;
  a.hdrOn = s.hdrOn;
  a.asSdr = s.asSdr;
  a.dolbyVision = s.dolbyVision;
  a.signalled = true;
  a.composite = m_guiCompositing && m_compositeShader && !m_compositeSdrWide &&
                m_compositeTransfer == AVCOL_TRC_SMPTE2084;
  a.native = m_outputHandover.HoldsOutput();
  a.asleep = s.asleep;
  a.regions = s.regions;
  a.stereo = s.stereo;
  a.hotplug = DVMenusHotplugs() != m_hdr10MenusVideoHotplugs;
  a.display = Hdr10MenusDisplay();
  const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now().time_since_epoch())
                         .count();
  if (!CHdr10Menus::AfterVideo(a, m_hdr10MenusPolicy.Waiting(nowMs)))
    return false;
  m_hdr10MenusBackPending = true;
  return true;
}

void CWinSystemGbmGLESContext::Hdr10MenusPresented(bool rendered)
{
  if (!m_hdr10Menus || m_hdr10MenusShown || !rendered)
    return;
  m_hdr10MenusShown = true;
  m_hdr10MenusShownAt = std::chrono::steady_clock::now();
}

bool CWinSystemGbmGLESContext::SetHDR(const VideoPicture* videoPicture)
{
  SdrMenusEnd();
  if (!videoPicture)
  {
    // Hades: the renderer of a video that went out in HDR10 ends, and gives the output back to the menus in
    // HDR10 (Hdr10MenusAfterVideo(), from its SetGuiCompositing() just before): the display is told their
    // metadata in place of the video's, and the TV keeps its picture mode
    if (std::exchange(m_hdr10MenusBackPending, false))
    {
      m_hdr10Menus = true;
      m_hdr10MenusShown = false;
      m_hdr10MenusHotplugs = DVMenusHotplugs();
      m_hdr10MenusWhite = 0;
      if (Hdr10MenusSignal())
      {
        // (... and its SetColorimetry() without a picture, which follows, keeps theirs)
        m_hdr10MenusBackColour = true;
        m_hdr10MenusPolicy.Tell(CHdr10Menus::Why::NONE);
        CLog::Log(LOGINFO, "HDR output: the video that went out in HDR10 ended: the menus take the output back in "
                           "HDR10, and the TV keeps its picture mode");
        if (auto* gui = CServiceBroker::GetGUI())
          gui->GetWindowManager().MarkDirty();
        return true;
      }
      Hdr10MenusEnd("the display could not be told their HDR10 metadata at the end of the video", true);
      return false;
    }
    // ... anything else that takes the HDR signalling away while they go out (another display, another output):
    // they end, and their composite with them
    if (m_hdr10Menus)
    {
      Hdr10MenusEnd("the HDR signalling of the output is taken away (another display, or another output)", false);
      return false;
    }
  }
  else
  {
    // (a renderer that turned the composite off and asks for HDR again without having taken it away: the
    // composite goes, and that renderer sets its own up)
    if (std::exchange(m_hdr10MenusBackPending, false))
      SetGuiCompositing(0);
    Hdr10MenusVideoStarts(*videoPicture);
  }
  const bool sent = CWinSystemGbm::SetHDR(videoPicture);
  // Hades: whether a video's picture of PQ is told to the display now, for the end of that video
  // (Hdr10MenusAfterVideo()); not one drawn for native output (HDR over the tunnel), whose end is native output's,
  // nor a 3D one
  const bool hdr10 = videoPicture && sent && videoPicture->color_transfer == AVCOL_TRC_SMPTE2084;
  m_hdr10MenusVideoHdr =
      hdr10 && !m_dvRendererNative && !KODI::UTILS::STEREO3D::IsStereo(videoPicture->stereoMode);
  if (m_hdr10MenusVideoHdr)
    m_hdr10MenusVideoHotplugs = DVMenusHotplugs();
  // ... and a video that took the output from them and does not go out in HDR10 after all: the composite of
  // their GUI goes (its renderer turns its own on where its HDR is passed through)
  if (std::exchange(m_hdr10MenusHanded, false) && !hdr10)
  {
    CLog::Log(LOGINFO, "HDR output: the video that took the output from the menus in HDR10 does not go out in "
                       "HDR10: the composite of their GUI ends");
    SetGuiCompositing(0);
  }
  return sent;
}

void CWinSystemGbmGLESContext::SetColorimetry(const VideoPicture* videoPicture)
{
  SdrMenusEnd();
  if (!videoPicture)
  {
    // Hades: the menus in HDR10 took the output back at the end of a video (SetHDR()): their colorimetry, set
    // with their HDR signalling, stays
    if (std::exchange(m_hdr10MenusBackColour, false) && m_hdr10Menus)
      return;
    // ... anything else that sets the colorimetry of the interface again while they go out (another display,
    // another output): they end
    if (m_hdr10Menus)
    {
      Hdr10MenusEnd("the colorimetry of the output is set again (another display, or another output)", false);
      return;
    }
  }
  else
    Hdr10MenusVideoStarts(*videoPicture);
  CWinSystemGbm::SetColorimetry(videoPicture);
}

// Hades: an SDR video sent in HDR10 (videoscreen.hadessdrashdr10; CSdrAsHdr10): its renderer draws it as it draws any
// SDR picture, into a framebuffer of 10 bits (BindSdrVideoFbo()), and the composite shader makes it PQ in BT.2020, as
// it makes the GUI over it, exactly or taken up on the curve of brighter than mastered; the output is that of an HDR10
// video, with the static metadata of that picture
CWinSystemGbmGLESContext::SdrAsHdr10Choice CWinSystemGbmGLESContext::SdrAsHdr10Now(unsigned int video)
{
  {
    std::unique_lock lock(m_sdrAsHdr10Lock);
    if (m_sdrAsHdr10Choice.made && m_sdrAsHdr10Choice.video == video)
      return m_sdrAsHdr10Choice;
  }
  // (decided with nothing held, and published where no other thread did meanwhile)
  SdrAsHdr10Choice now;
  now.made = true;
  now.video = video;
  const auto settings = SettingsNow();
  now.mode = CSdrAsHdr10::ModeOf(settings && settings->GetSetting(CSdrAsHdr10::SETTING)
                                     ? settings->GetInt(CSdrAsHdr10::SETTING)
                                     : 0);
  if (now.mode != CSdrAsHdr10::OFF)
  {
    CSdrAsHdr10::State s;
    s.mode = now.mode;
    s.hdrOn = IsHDRDisplaySettingEnabled();
    s.asSdr = Hdr10MenusAsSdrSetting();
    s.stereo = GetGfxContext().GetStereoMode() != RenderStereoMode::OFF;
    s.display = Hdr10MenusDisplay();
    s.gles3 = m_renderableType == EGL_OPENGL_ES3_BIT;
    now.why = CSdrAsHdr10::Check(s);
    DVBrighterShape(settings, video, now.start, now.held);
    // (the peak set for the mapping to the display where that is on, else the EDID's: Hdr10AdaptDecide())
    const bool byHand = settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10MAP) &&
                        settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10MAP) != 0 &&
                        settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10PEAK);
    const double declared = DisplayHdrPeak();
    now.peak = CSdrAsHdr10::PeakOf(
        byHand ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10PEAK) : 0.0, declared);
    now.peakKnown = byHand || declared > 0.0;
  }
  std::unique_lock lock(m_sdrAsHdr10Lock);
  if (!m_sdrAsHdr10Choice.made || m_sdrAsHdr10Choice.video != video)
  {
    m_sdrAsHdr10Choice = now;
    if (now.mode != CSdrAsHdr10::OFF && now.why != CSdrAsHdr10::Why::NONE)
      CLog::Log(LOGINFO, "HDR output: this SDR video goes out in SDR, not in HDR10 (videoscreen.hadessdrashdr10): {}",
                CSdrAsHdr10::Text(now.why));
  }
  return m_sdrAsHdr10Choice;
}

bool CWinSystemGbmGLESContext::SdrAsHdr10Wanted(const VideoPicture& picture, float fps)
{
  if (!DVMenusSdrPicture(picture))
    return false;
  const SdrAsHdr10Choice choice = SdrAsHdr10Now(ProfileVideoOf(picture));
  if (choice.mode == CSdrAsHdr10::OFF || choice.why != CSdrAsHdr10::Why::NONE || choice.failed)
    return false;
  // (not at a rate whose mode the link carried with 8 bits undithered: SdrAsHdr10Update())
  std::unique_lock lock(m_sdrAsHdr10Lock);
  return m_sdrAsHdr10Link8Hotplugs != DVMenusHotplugs() ||
         std::find(m_sdrAsHdr10Link8.begin(), m_sdrAsHdr10Link8.end(),
                   static_cast<int>(std::lround(fps * 1000.0f))) == m_sdrAsHdr10Link8.end();
}

bool CWinSystemGbmGLESContext::SdrAsHdr10Range(const SdrAsHdr10Choice& choice,
                                               int white,
                                               dvbridge_graphics_range& range,
                                               const char** why)
{
  const int expansion = CSdrAsHdr10::ExpansionOf(choice.mode);
  if (expansion == 0)
    return dvbridge_graphics_range_of(2.03 * white, &range);
  return dvbridge_graphics_range_expanded_shaped(2.03 * white, expansion == DVBRIDGE_BRIGHTER_MIDTONES, choice.start,
                                                 choice.held, dvbridge_graphics_pq_code(choice.peak), &range, why);
}

void CWinSystemGbmGLESContext::SdrAsHdr10Picture(const VideoPicture& picture, VideoPicture& output)
{
  const int white = GuiWhiteForOutput();
  dvbridge_graphics_range range{};
  const bool made = SdrAsHdr10Range(SdrAsHdr10Now(ProfileVideoOf(picture)), white, range, nullptr);
  output.SetParams(picture);
  output.hdr10PlusVsif.reset();
  output.color_range = 0;
  Hdr10PictureOf(output,
                 CSdrAsHdr10::MetadataOf(white, made && range.top ? UTILS::PqLevelToNits(range.top) : 0.0),
                 picture.iWidth, picture.iHeight);
}

bool CWinSystemGbmGLESContext::SdrAsHdr10Begin(const VideoPicture& picture, float fps)
{
  if (!m_guiCompositing || !m_compositeShader || !m_compositeShader->IsPQ() || !m_compositeShader->CanExpand())
    return false;
  m_dvMenusSdrFboFailed = false;
  m_sdrAsHdr10Taken = SdrAsHdr10Now(ProfileVideoOf(picture));
  m_sdrAsHdr10Source = std::make_unique<VideoPicture>();
  m_sdrAsHdr10Source->SetParams(picture);
  m_sdrAsHdr10Fps = fps;
  m_sdrAsHdr10White = GuiWhiteForOutput();
  m_sdrAsHdr10FailedTold = false;
  m_sdrAsHdr10 = true;
  dvbridge_graphics_range range{};
  const char* why = nullptr;
  const bool made = SdrAsHdr10Range(m_sdrAsHdr10Taken, m_sdrAsHdr10White, range, &why);
  const double top = made && range.top ? UTILS::PqLevelToNits(range.top) : 0.0;
  const CHdr10Menus::Metadata m = CSdrAsHdr10::MetadataOf(m_sdrAsHdr10White, top);
  const SdrAsHdr10Choice& c = m_sdrAsHdr10Taken;
  std::string how = "as it was mastered";
  if (top > 0.0)
    how = StringUtils::Format(
        "taken up on the curve of brighter than mastered ({}{}): its white goes to {:.1f} cd/m2 and its luma above "
        "{:.1f} cd/m2 goes up, towards {} cd/m2 ({}); the GUI and the subtitles over it do not",
        c.mode == CSdrAsHdr10::MIDTONES ? "highlights and mid-tones" : "highlights",
        DVBrighterShapeText(c.start, c.held), top, UTILS::PqLevelToNits(range.knee), std::lround(c.peak),
        c.peakKnown ? "the display's peak" : "the display declares no peak: that of most HDR10");
  else if (c.mode != CSdrAsHdr10::EXACT)
    how = StringUtils::Format("as it was mastered, not taken up: {}", why ? why : "its curve could not be made");
  CLog::Log(LOGINFO,
            "HDR output: this SDR video ({}x{}) goes out in HDR10 (videoscreen.hadessdrashdr10, a matter of taste: SDR "
            "is what it was made for): drawn at 10 bits a component and made PQ in BT.2020 as the GUI is, its white "
            "at the GUI's ({:.1f} cd/m2, tone curve {}), {}. The display is told a mastering display of BT.709 "
            "primaries, {} cd/m2 at most, MaxCLL {} and MaxFALL {} cd/m2. The 3D LUT of the display for SDR is not "
            "used for it",
            picture.iWidth, picture.iHeight, 2.03 * m_sdrAsHdr10White,
            CGuiCompositeShaderGLES::CurveName(m_compositeShader->GetGamma()), how, m.maxLuminance, m.maxCll,
            m.maxFall);
  return true;
}

void CWinSystemGbmGLESContext::SdrAsHdr10Failed(const char* why)
{
  if (std::exchange(m_sdrAsHdr10FailedTold, true) && m_sdrAsHdr10)
    return;
  CLog::Log(LOGWARNING, "HDR output: this SDR video goes out in SDR, not in HDR10 (videoscreen.hadessdrashdr10): {}", why);
  // (its renderer is configured again with its next picture: SdrAsHdr10Wanted())
  std::unique_lock lock(m_sdrAsHdr10Lock);
  m_sdrAsHdr10Choice.failed = true;
}

void CWinSystemGbmGLESContext::SdrAsHdr10Update()
{
  // An Intel link that carries HDR at 8 bits drops the 2 lower ones of what is drawn here (LinkDither.h: Kodi's
  // dither for it is of the shaders of HDR video, not of this conversion): bands that SDR at 8 bits does not have.
  // Remembered with the rate of the video, whose mode has that link, until the display changes.
  if (m_linkDither)
  {
    if (!m_sdrAsHdr10FailedTold)
    {
      std::unique_lock lock(m_sdrAsHdr10Lock);
      if (const unsigned int hotplugs = DVMenusHotplugs(); m_sdrAsHdr10Link8Hotplugs != hotplugs)
      {
        m_sdrAsHdr10Link8.clear();
        m_sdrAsHdr10Link8Hotplugs = hotplugs;
      }
      m_sdrAsHdr10Link8.push_back(static_cast<int>(std::lround(m_sdrAsHdr10Fps * 1000.0f)));
    }
    SdrAsHdr10Failed("in this mode the link carries HDR at 8 bits, where its gradients would show bands that they do "
                     "not have in SDR");
    return;
  }
  // the white of the GUI changed ("GUI and subtitle brightness in HDR"): the metadata follow it, as the tables of the
  // composite and the curve do
  const int white = GuiWhiteForOutput();
  if (white == m_sdrAsHdr10White)
    return;
  m_sdrAsHdr10White = white;
  VideoPicture output;
  SdrAsHdr10Picture(*m_sdrAsHdr10Source, output);
  const bool sent = CWinSystemGbm::SetHDR(&output);
  NoteSourceColour(m_sdrAsHdr10Source.get());
  if (!sent)
    SdrAsHdr10Failed("the display could not be told the HDR10 metadata of the new white of the GUI");
}

bool CWinSystemGbmGLESContext::BeginSdrAsHdr10Video()
{
  if (!m_sdrAsHdr10)
    return false;
  if (m_compositeShader && BindSdrVideoFbo("that goes out in HDR10"))
    return true;
  SdrAsHdr10Failed("it could not be converted (no framebuffer of 10 bits, or no composite of the GUI)");
  return false;
}

void CWinSystemGbmGLESContext::EndSdrAsHdr10Video()
{
  if (!std::exchange(m_dvMenusSdrBound, false))
    return;
  const auto target = static_cast<GLuint>(m_dvMenusSdrPrevious);
  glBindFramebuffer(GL_FRAMEBUFFER, target);
  dvbridge_graphics_range range{};
  const bool up = m_compositeShader &&
                  SdrAsHdr10Range(m_sdrAsHdr10Taken, m_compositeShader->GetReferenceWhite(), range, nullptr) &&
                  range.top != 0;
  DrawSdrVideoInto(target, m_nWidth, m_nHeight, false, up ? &range : nullptr);
  m_sdrAsHdr10Shown = !up                                                ? "exact"
                      : m_sdrAsHdr10Taken.mode == CSdrAsHdr10::MIDTONES ? "midtones"
                                                                        : "highlights";
}

// Hades: turning "HDR10 for the menus" on is kept only if the user says so (CDVMenusKeep, with one signal), as
// for Dolby Vision for the menus: a display that takes HDR10 badly may show a picture that cannot be read, and the
// setting that did it is in the menus. The question is asked once the menus have gone out in HDR10 and the display
// had a moment to show them; it is put by the application thread, and anything but a yes turns the setting off,
// which ends them by itself (CHdr10Menus::Stays()).
void CWinSystemGbmGLESContext::Hdr10MenusKeepStep()
{
  if (m_hdr10MenusKeep.Asking())
    return;
  const auto now = std::chrono::steady_clock::now();
  if (now - m_hdr10MenusKeepAt < std::chrono::milliseconds(250))
    return;
  m_hdr10MenusKeepAt = now;
  const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
  const bool setting = Hdr10MenusSetting();
  const bool wasArmed = m_hdr10MenusKeep.Armed();
  m_hdr10MenusKeep.Observe(setting, nowMs);
  if (!wasArmed && m_hdr10MenusKeep.Armed())
    CLog::Log(LOGINFO, "HDR output: HDR10 for the menus was turned on: once the menus go out in HDR10, the user is "
                       "asked to keep it, and it goes back to off unless they say yes");
  if (!m_hdr10MenusKeep.Armed())
    return;

  CDVMenusKeep::Input in;
  in.setting = setting;
  in.live = m_hdr10Menus && m_hdr10MenusShown;
  in.liveForMs =
      in.live ? std::chrono::duration_cast<std::chrono::milliseconds>(now - m_hdr10MenusShownAt).count() : 0;
  in.nowMs = nowMs;
  const auto gui = CServiceBroker::GetGUI();
  const auto dialog =
      gui ? gui->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO) : nullptr;
  in.canShow = gui && gui->GetSkinInfo() && dialog && !dialog->IsDialogRunning() &&
               !gui->GetWindowManager().HasModalDialog(true) && !g_application.IsStopping();
  switch (m_hdr10MenusKeep.Next(in))
  {
    case CDVMenusKeep::Step::NOTHING:
      return;
    case CDVMenusKeep::Step::DROP_OFF:
      CLog::Log(LOGINFO, "HDR output: HDR10 for the menus was turned off again: nobody is asked");
      return;
    case CDVMenusKeep::Step::DROP_LATE:
      CLog::Log(LOGINFO,
                "HDR output: HDR10 for the menus was turned on {} minutes ago and the menus did not go out in "
                "HDR10 in that time (the lines above say why): nobody is asked, and the setting stays on",
                CDVMenusKeep::ARMED_MAX_MS / 60000);
      return;
    case CDVMenusKeep::Step::REVERT_NOT_SHOWN:
      CLog::Log(LOGWARNING,
                "HDR output: HDR10 for the menus is not kept: the question could not be shown for {} s (another "
                "dialog stayed open); the setting goes back to off",
                CDVMenusKeep::NOT_SHOWN_MAX_MS / 1000);
      if (const auto settings = CServiceBroker::GetSettingsComponent()
                                    ? CServiceBroker::GetSettingsComponent()->GetSettings()
                                    : nullptr)
      {
        settings->SetBool(CHdr10Menus::SETTING, false);
        settings->Save();
      }
      return;
    case CDVMenusKeep::Step::ASK:
      break;
  }

  // (posted: the question blocks, and a frame is not the place; the application thread runs it between two
  // frames, and the window system is the one of then)
  const auto messenger = CServiceBroker::GetAppMessenger();
  if (!messenger)
  {
    m_hdr10MenusKeep.Abandon();
    return;
  }
  struct Call
  {
    KODI::MESSAGING::ThreadMessageCallback message;
  };
  auto* call = new Call{};
  call->message.userptr = call;
  // (freed if Kodi stops before it is run)
  call->message.discard = [](void* data) { delete static_cast<Call*>(data); };
  call->message.callback = [](void* data)
  {
    std::unique_ptr<Call> owned(static_cast<Call*>(data));
    if (auto* gbm = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem()))
      gbm->Hdr10MenusAskKeep();
  };
  messenger->PostMsg(TMSG_CALLBACK, -1, -1, &call->message);
}

void CWinSystemGbmGLESContext::Hdr10MenusAskKeep()
{
  namespace HELPERS = KODI::MESSAGING::HELPERS;
  const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now().time_since_epoch())
                         .count();
  if (g_application.IsStopping())
  {
    m_hdr10MenusKeep.Abandon();
    return;
  }
  const auto gui = CServiceBroker::GetGUI();
  const auto dialog =
      gui ? gui->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO) : nullptr;
  // (what was true when it was posted may not be now: another question is open, or the menus left HDR10)
  if (!dialog || dialog->IsDialogRunning() || !(m_hdr10Menus && m_hdr10MenusShown))
  {
    m_hdr10MenusKeep.NotAsked(nowMs);
    return;
  }
  std::string text = CGUIUtils::GetHadesString(63924, 57865);
  StringUtils::Replace(text, "{0}", std::to_string(CDVMenusKeep::ASK_SECONDS));
  CLog::Log(LOGINFO, "HDR output: the user is asked to keep HDR10 for the menus ({} s)", CDVMenusKeep::ASK_SECONDS);
  // (the default button is "No": a dialog that something else closes answers no, and only a press of "Yes" keeps
  // the setting)
  const HELPERS::DialogResponse answer = HELPERS::ShowYesNoDialogText(
      CVariant{CGUIUtils::GetHadesString(63922, 57863)}, CVariant{text}, CVariant{}, CVariant{},
      CDVMenusKeep::ASK_SECONDS * 1000);
  if (g_application.IsStopping())
  {
    m_hdr10MenusKeep.Abandon();
    return;
  }
  const auto settings = CServiceBroker::GetSettingsComponent()
                            ? CServiceBroker::GetSettingsComponent()->GetSettings()
                            : nullptr;
  const bool on = settings && Hdr10MenusSetting();
  const bool yes = answer == HELPERS::DialogResponse::CHOICE_YES;
  const bool off = m_hdr10MenusKeep.Answered(yes, on);
  const char* what = yes ? "yes"
                     : answer == HELPERS::DialogResponse::CHOICE_NO
                         ? "no, Back, or the time ran out"
                         : "no answer: the dialog was closed by something else";
  if (yes)
    CLog::Log(LOGINFO, "HDR output: HDR10 for the menus is kept: the user said yes");
  else if (off)
  {
    CLog::Log(LOGWARNING,
              "HDR output: HDR10 for the menus is not kept ({}): the setting goes back to off, and the menus "
              "go out in SDR again",
              what);
    settings->SetBool(CHdr10Menus::SETTING, false);
    if (!settings->Save())
      CLog::Log(LOGWARNING, "HDR output: the settings could not be saved with HDR10 for the menus off");
  }
  else
    CLog::Log(LOGINFO, "HDR output: HDR10 for the menus was turned off meanwhile ({}): nothing to revert",
              what);
}

bool CWinSystemGbmGLESContext::DVEndOfStreamWanted() const
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
  return DVBRIDGE::EndOfStreamFrame(
      advanced && advanced->m_videoDVEndOfStream, m_outputHandover.TransportOn(),
      (m_dvBridge && m_dvBridge->LowLatency()) || m_outputHandover.HeldHdr10Tunnel(),
      m_dvEndOfStreamSent);
}

void CWinSystemGbmGLESContext::PresentDVEndOfStream()
{
  // (once for the restoration that follows: not again when it is refused and tried again)
  m_dvEndOfStreamSent = true;
  unsigned int packets = 0;
  // Hades: checked against the mode on the output, and against what a commit takes of the window,
  // before anything is drawn: a frame that would not go out as a frame of the transport is not
  // drawn, swapped or committed, and the request that Kodi has queued stays as it is
  // (DVBRIDGE::EndOfStreamUnfit())
  const char* why = !m_dvBridge ? "there is no bridge" : DVEndOfStreamUnfit();
  bool shown = false;
  if (!why && m_dvBridge->DrawEndOfStream(0, m_nWidth, m_nHeight, true, packets, why))
  {
    // a transport frame like the others, in a commit that waits for its flip; the restoration
    // follows it
    glFinish();
    const bool swapped = SwapOutputBuffers();
    shown = swapped && FlipDVBridgePage(m_outputHandover, false);
    if (!shown)
      why = swapped ? "its buffer could not be presented" : "its buffer could not be swapped";
  }
  if (shown)
    CLog::Log(LOGINFO,
              "DVBridge: native Dolby Vision left with one more transport frame, black, whose {} "
              "metadata packets have EOS set (video/dveos, a comparison), before the output is "
              "restored",
              packets);
  else
    CLog::Log(LOGWARNING,
              "DVBridge: native Dolby Vision left without the frame that marks the end of the "
              "signal (video/dveos): {}; the output is restored as it is without it",
              why ? why : "not drawn");
}

bool CWinSystemGbmGLESContext::EndDVBridge(bool tellModeset, bool withMode)
{
  // Hades: whatever ends native output ends the menus in Dolby Vision (for a video, unless that hands it
  // over: m_dvMenusVideo, for the player information)
  if (std::exchange(m_dvMenus, false))
    m_dvMenusVideo = 2;
  m_dvMenusSdr = false;
  m_dvMenusSdrOpen = false;
  m_dvFromMenus = false;
  // (Any restoration ends the wait of EndDVBridgeAfterVideo(). One that ends it puts back, after the
  // output state of before the video, what Kodi has asked for since: the renderer that went cleared
  // the HDR metadata and the colorimetry while it waited.)
  if (m_dvEndDeferred.exchange(false))
    m_dvRestoreRequeue = true;
  m_dvHandOver = false; // (Hades: and a move's wait for the next video, CDVModeMove)
  // Hades: ... and the wait of the output set up with the Dolby Vision signal for a video
  // (CDVStartSignal), neither taken nor failed where nothing else said so
  if (m_dvStartWaits.exchange(false))
    m_dvStart.Ended();
  m_dvStartFirstFrame = false;
  m_dvFrame = false;
  m_tunnelPacket.reset();
  m_tunnelLight.reset();
  m_tunnelSerial = 0;
  // Hades: the box of what was drawn over the picture is of this output, not of the next one
  // (DVCoverBox()); a mask still on its way is dropped when it comes
  m_coverKnown = false;
  m_coverStale = m_coverPending;
  // Hades: the next native output measures from the start (on the render thread, DVMeasureReady());
  // so does HDR10+ sent as Dolby Vision where its statistics are missing (DVHdr10PlusMetadata())
  m_dvMeasureRestart = true;
  m_dvFillRestart = true;
  // Hades: no frame of native output is on the screen to be kept (KeepDVBridgeFrame())
  m_dvShown = {};
  m_dvPrepared = {};
  m_dvRepeat = false;
  m_dvVerifyPending = false;
  m_dvVerifyShownCopied = false;
  m_dvFailedFrames = 0;
  m_dvRefusedRun.Reset();
  m_dvShownTime = {};
  m_dvLastShownPts = DVD_NOPTS_VALUE;
  m_dvWorked = false;
  // Never reset Kodi's ordinary HDR GUI compositor unless we owned DV output.
  if (!m_outputHandover.HoldsOutput())
  {
    m_dvRestoreRequeue = false;
    return true;
  }
  // (the output is put back, which turns it off and on with some drivers: the outputs are not
  // looked at for a while, also when this has to be tried again)
  VideoSeen();
  if (m_outputHandover.HoldsOutput())
  {
    // The flip of the last frame, when its commit did not wait for it: the restoration goes in
    // after it. The drivers that use the helpers of the kernel would wait for it themselves;
    // nvidia-drm applies a commit that waits at once, and waits for the flips before it only
    // then.
    WaitDVBridgeFlip();
    // Hades: the end of the signal marked first by one more transport frame, as a comparison for a
    // display (video/dveos, off: DVBRIDGE::EndOfStreamFrame()). Where the restoration goes out with
    // the mode that Kodi sets next, SetFullScreen() sent it before that mode was selected.
    if (DVEndOfStreamWanted())
      PresentDVEndOfStream();
    // Restore signaling with a clean ordinary framebuffer, never tunnel pixels.
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glFinish();
    // Hades: leaving the transport is a full modeset with every backend: told as a change of mode
    // (CHeldModeAnnouncement::Modeset()), unless the change of mode that it goes with tells of
    // itself, it is made again after a refusal, or the window goes
    if (tellModeset && m_outputHandover.TransportOn() && !withMode && !m_dvRestoreFailures)
      m_modeAnnounce.Modeset();
    // Hades: a mode that native output moved into, and that no frame of it carried (CDVModeMove),
    // goes with this restoration, in one commit
    const bool restored = SwapOutputBuffers() && FlipDVBridgePage(m_outputHandover, true, nullptr,
                                                                  withMode || m_dvMovePending);
    if (!restored)
    {
      // Retried once a second while the display refuses it (switched off): logged sparingly.
      if (++m_dvRestoreFailures <= 3 || m_dvRestoreFailures % 60 == 0)
        CLog::Log(LOGERROR,
                  "DVBridge: output restoration failed; retaining scanout state ({} in a row)",
                  m_dvRestoreFailures);
      glEnable(GL_SCISSOR_TEST);
      return false;
    }
    m_dvRestoreFailures = 0;
    m_dvRestoreRequeue = false;
    m_dvMovePending = false;
    m_dvEndOfStreamSent = false;
    // The next back buffer can still hold a packed transport frame: the ordinary output starts
    // from black, never from tunnel pixels. Kodi's GUI relies on the scissor test staying on
    // (only ResetRenderSystem() and ApplyStateBlock() turn it on again).
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
  }
  DVNativeOutputEnds(true);
  SetGuiCompositing(0);
  CLog::Log(LOGDEBUG, "DVBridge: ordinary display state restored");
  return true;
}

namespace
{
// SMPTE ST 2084 EOTF: a 12-bit PQ code value in cd/m2.
double PQToNits(int code)
{
  constexpr double m1 = 2610.0 / 16384.0;
  constexpr double m2 = 2523.0 / 4096.0 * 128.0;
  constexpr double c1 = 3424.0 / 4096.0;
  constexpr double c2 = 2413.0 / 4096.0 * 32.0;
  constexpr double c3 = 2392.0 / 4096.0 * 32.0;
  const double e = std::pow(std::clamp(code, 0, 4095) / 4095.0, 1.0 / m2);
  return 10000.0 * std::pow(std::max(e - c1, 0.0) / (c2 - c3 * e), 1.0 / m1);
}

// Hades: what a fidelity step-down level changes (dvbridge_render_set_step()), with the composer of
// ETSI GS CCM 001 (ccm) or libplacebo's reshaping
const char* DVStepWhat(int level, bool ccm)
{
  if (ccm && level > 0)
  {
    switch (level)
    {
      case 1:
        return "the luma of the enhancement layer is resampled between columns from two samples; a "
               "picture shown larger than it is as HDR10 or SDR is mapped to the display before it is "
               "made larger";
      case 2:
        return "the enhancement layer is resampled from the two nearest samples";
      default:
        return "the enhancement layer is resampled from the two nearest samples, and the composed "
               "chroma is scaled up bilinearly; a picture shown smaller than it is is scaled down "
               "through textures of half floats";
    }
  }
  switch (level)
  {
    case 0:
      return "nothing, the faithful picture";
    case 1:
      return "the chroma of the base layer is scaled up bilinearly";
    case 2:
      return "the chroma of both layers is scaled up bilinearly";
    default:
      return "the chroma of both layers and the luma of the enhancement layer are scaled up "
             "bilinearly";
  }
}

// Hades: the fidelity step-down levels of the frames of a period of the log
std::string DVStepText(int low, int high, bool forced)
{
  if (low < 0)
    return "level (no frame timed)";
  return (low == high ? StringUtils::Format("level {}", low)
                      : StringUtils::Format("levels {} to {}", low, high)) +
         (forced ? " (forced)" : "");
}

// Hades: how many extension blocks of each level there are among these
std::map<unsigned int, unsigned int> CountLevels(const uint8_t* levels, unsigned int count)
{
  std::map<unsigned int, unsigned int> counts;
  for (unsigned int i = 0; i < count; ++i)
    counts[levels[i]]++;
  return counts;
}

// ... in the player information: "L1 L2x3 L5 L254", by level
std::string DescribeLevels(const std::map<unsigned int, unsigned int>& counts)
{
  std::string text;
  for (const auto& [level, count] : counts)
  {
    if (!count)
      continue;
    if (!text.empty())
      text += ' ';
    text += "L" + std::to_string(level);
    if (count > 1)
      text += "x" + std::to_string(count);
  }
  return text;
}

// Hades: the cells of the table of the levels (which the file has, which Hades acts on, which the
// display is sent), one property per level of PLAYERINFO::MetadataLevels(), so that a skin draws
// them in columns of their own with whatever font it has
const char* const LEVEL_CELLS[3][12] = {
    {"hades.dv.lvfile.1", "hades.dv.lvfile.2", "hades.dv.lvfile.3", "hades.dv.lvfile.4",
     "hades.dv.lvfile.5", "hades.dv.lvfile.6", "hades.dv.lvfile.8", "hades.dv.lvfile.9",
     "hades.dv.lvfile.10", "hades.dv.lvfile.11", "hades.dv.lvfile.254", "hades.dv.lvfile.255"},
    {"hades.dv.lvused.1", "hades.dv.lvused.2", "hades.dv.lvused.3", "hades.dv.lvused.4",
     "hades.dv.lvused.5", "hades.dv.lvused.6", "hades.dv.lvused.8", "hades.dv.lvused.9",
     "hades.dv.lvused.10", "hades.dv.lvused.11", "hades.dv.lvused.254", "hades.dv.lvused.255"},
    {"hades.dv.lvsent.1", "hades.dv.lvsent.2", "hades.dv.lvsent.3", "hades.dv.lvsent.4",
     "hades.dv.lvsent.5", "hades.dv.lvsent.6", "hades.dv.lvsent.8", "hades.dv.lvsent.9",
     "hades.dv.lvsent.10", "hades.dv.lvsent.11", "hades.dv.lvsent.254", "hades.dv.lvsent.255"}};

// Hades: the values of the metadata levels that the player information shows beyond L1, L2, L5 and
// L6 (which it has had since the overview page), and the table of the levels: which the file has,
// which Hades acts on, which the display is sent (KODI::UTILS::PLAYERINFO::LevelTable)
void PublishLevelValues(std::map<std::string, std::string>& info,
                        const CDVBridgeGLES::LevelDetail& lv,
                        const std::vector<int>& sent,
                        bool sentKnown,
                        KODI::UTILS::PLAYERINFO::LevelPath path,
                        bool trims)
{
  using namespace KODI::UTILS::PLAYERINFO;
  const std::string sep = ", ";
  if (lv.l3)
    info["hades.dv.l3"] = StringUtils::Format("{:+d} / {:+d} / {:+d}", lv.l3Offsets[0],
                                              lv.l3Offsets[1], lv.l3Offsets[2]);
  if (lv.l4)
    info["hades.dv.l4"] = StringUtils::Format("{:.0f} / {}", PQToNits(lv.l4Anchor), lv.l4Power);
  std::string text;
  for (unsigned int i = 0; i < lv.l8Count; ++i)
    text += (i ? sep : std::string()) + std::to_string(lv.l8Ids[i]);
  info["hades.dv.l8"] = text;
  if (lv.l9)
    info["hades.dv.l9"] = lv.l9Primaries;
  text.clear();
  for (unsigned int i = 0; i < lv.l10Count; ++i)
    text += (i ? sep : std::string()) +
            StringUtils::Format("{}: {:.0f}", lv.l10Ids[i], PQToNits(lv.l10MaxPq[i]));
  info["hades.dv.l10"] = text;
  if (lv.l11)
    info["hades.dv.l11"] =
        StringUtils::Format("{} / {} / {}", lv.l11Type, lv.l11White, lv.l11Reference);
  if (lv.l254)
    info["hades.dv.l254"] = StringUtils::Format("{} / {}", lv.l254Mode, lv.l254Version);
  if (lv.l255)
    info["hades.dv.l255"] = StringUtils::Format("{} / {}", lv.l255Mode, lv.l255Version);
  if (lv.composer)
  {
    // Two rows, each value saying its fields: the bits, "BL 10 + EL 10" (the base layer, and the
    // enhancement layer where its residual is used) and those of the result, "12", which the skin
    // says in words after them ("BL 10 + EL 10, out 12"); the maps, "Y poly, Cb/Cr MMR, NLQ" (how
    // each component is mapped, the components mapped alike together, and the NLQ of the residual)
    static const char* const kinds[] = {"-", "poly", "MMR", "poly+MMR"};
    info["hades.dv.composebits"] = lv.nlq
                                       ? StringUtils::Format("BL {} + EL {}", lv.blBits, lv.elBits)
                                       : StringUtils::Format("BL {}", lv.blBits);
    info["hades.dv.composeout"] = std::to_string(lv.vdrBits);
    const unsigned int y = lv.curve[0] & 3, cb = lv.curve[1] & 3, cr = lv.curve[2] & 3;
    std::string maps;
    if (y == cb && cb == cr)
      maps = StringUtils::Format("Y/Cb/Cr {}", kinds[y]);
    else if (cb == cr)
      maps = StringUtils::Format("Y {}, Cb/Cr {}", kinds[y], kinds[cb]);
    else
      maps = StringUtils::Format("Y {}, Cb {}, Cr {}", kinds[y], kinds[cb], kinds[cr]);
    info["hades.dv.composemaps"] = maps + (lv.nlq ? ", NLQ" : "");
  }
  if (lv.count)
  {
    const std::vector<int> file(lv.levels, lv.levels + lv.count);
    const auto table = LevelTable(file, sent, sentKnown, path, trims);
    info["hades.dv.lvhead"] = table[0];
    info["hades.dv.lvfile"] = table[1];
    info["hades.dv.lvused"] = table[2];
    info["hades.dv.lvsent"] = table[3];
    for (size_t row = 0; row < 3 && MetadataLevels().size() == std::size(LEVEL_CELLS[0]); ++row)
    {
      const auto cells = LevelCells(table[row + 1]);
      for (size_t i = 0; i < cells.size(); ++i)
        info[LEVEL_CELLS[row][i]] = cells[i];
    }
  }
}

// Hades: the mode that is set, as the player information and the notice of the playback mode say
// it, and its refresh rate, both as the kernel takes it (an interlaced mode in fields:
// KODI::UTILS::ModeText(), ModeRefresh())
std::string ModeTextOf(const drmModeModeInfo& mode)
{
  return KODI::UTILS::ModeText(mode.hdisplay, mode.vdisplay, mode.clock, mode.htotal, mode.vtotal,
                               (mode.flags & DRM_MODE_FLAG_INTERLACE) != 0,
                               (mode.flags & DRM_MODE_FLAG_DBLSCAN) != 0, mode.vscan);
}

double ModeRefreshOf(const drmModeModeInfo& mode)
{
  return KODI::UTILS::ModeRefresh(mode.clock, mode.htotal, mode.vtotal,
                                  (mode.flags & DRM_MODE_FLAG_INTERLACE) != 0,
                                  (mode.flags & DRM_MODE_FLAG_DBLSCAN) != 0, mode.vscan);
}

// Hades: the mode that is set as the player information and the notice of the playback mode say it,
// and the refresh rate that the display gets: where a video goes at its own rate with VRR and the
// out-fences of its flips measured their rate, that rate ("2560x1440 @ 71.928 Hz (VRR)" in a mode of
// 359.999 Hz: what the display shows in its own information, VRR_VIDEO::ShownRefresh()); else the
// mode's (ModeTextOf())
std::string ShownModeTextOf(const drmModeModeInfo& mode,
                            const CWinSystemGbm& window,
                            double* hz = nullptr)
{
  const double modeHz = ModeRefreshOf(mode);
  const VRR_VIDEO::Shown shown = VRR_VIDEO::ShownRefresh(
      window.VrrVideoApplied(), modeHz, window.VrrVideoAskedHz(), window.VrrVideoMeasuredHz());
  if (hz)
    *hz = shown.hz;
  return shown.vrr ? KODI::UTILS::VrrModeText(mode.hdisplay, mode.vdisplay, shown.hz)
                   : ModeTextOf(mode);
}

// Hades: the mode of a frame-packed 3D output as the display gets it: the frame of both eyes and the
// lines between them ("1920x2205 @ 23.976 Hz"; STEREO::ScanoutHeight()), at the refresh rate of the
// mode, which is that of its 2D timing. The mode as it is where it has no frame packing.
std::string FramePackedModeTextOf(const drmModeModeInfo& mode, const STEREO::Mode& stereo)
{
  if (STEREO::LayoutOf(stereo.flags) != STEREO::Layout::FRAME_PACKING)
    return ModeTextOf(mode);
  return KODI::UTILS::ModeText(mode.hdisplay, STEREO::ScanoutHeight(stereo), mode.clock, mode.htotal,
                               mode.vtotal, (mode.flags & DRM_MODE_FLAG_INTERLACE) != 0,
                               (mode.flags & DRM_MODE_FLAG_DBLSCAN) != 0, mode.vscan);
}

// Hades: how the 3D output goes, for the player information (hades.out.stereo; the skin's words for
// it: HadesOvStereoVar, HadesOutStereoVar): nothing in 2D
const char* StereoShownCode(STEREO::Shown shown)
{
  switch (shown)
  {
    case STEREO::Shown::NONE:
      return "";
    case STEREO::Shown::FRAME_PACKING:
      return "fp";
    case STEREO::Shown::TOP_AND_BOTTOM:
      return "tab";
    case STEREO::Shown::SIDE_BY_SIDE_HALF:
      return "sbs";
    case STEREO::Shown::OTHER:
      return "other";
    case STEREO::Shown::OVER_UNDER_UNTOLD:
      return "overunder";
    case STEREO::Shown::SIDE_BY_SIDE_UNTOLD:
      return "sidebyside";
  }
  return "";
}

// Hades: the zoom to the active area of a Dolby Vision video (videoplayer.hadesactiveareazoom,
// ActiveAreaZoom.h), in the words of the player information: what it does now, or why it does
// nothing; empty with the setting off. It reads what the renderer said last (ACTIVEAREA::GetShown()):
// nothing is computed on the way of a picture.
std::string ActiveAreaZoomText(KODI::WINDOWING::SCREEN_SHAPE::NativeFit fit)
{
  using KODI::WINDOWING::SCREEN_SHAPE::NativeFit;
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  // (3.0: or the shape of the user's screen: ACTIVEAREA::ForShape())
  if (!settings || (!settings->GetBool(CSettings::SETTING_VIDEOPLAYER_HADESACTIVEAREAZOOM) &&
                    !CServiceBroker::GetWinSystem()->GetGfxContext().GetScreenShape().Any()))
    return "";
  // (native Dolby Vision in that shape, where it does not go in as any other film)
  const auto text = [](uint32_t id) { return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id); };
  switch (fit)
  {
    case NativeFit::UNKNOWN:
      return text(66865);
    case NativeFit::THERE:
      return EstuaryWord(54285, "Not needed: the screen already shows it as large as it can");
    case NativeFit::MOVED:
      return text(66880);
    case NativeFit::STAYS:
      return text(66864);
    case NativeFit::SMALLER:
      return text(66878);
    case NativeFit::NOT_SMOOTH:
      return text(66879);
    case NativeFit::NONE:
    case NativeFit::LARGER:
      break;
  }
  const ACTIVEAREA::Shown shown = ACTIVEAREA::GetShown();
  if (!shown.asked)
    return "";
  const auto fill = [](std::string text, const std::string& first, const std::string& second)
  {
    StringUtils::Replace(text, "{0}", first);
    StringUtils::Replace(text, "{1}", second);
    return text;
  };
  if (shown.on)
    return fill(EstuaryWord(54281, "On: {0}, enlarged {1} times"),
                StringUtils::Format("{}x{} ({:.2f}:1)", shown.area.Width(), shown.area.Height(),
                                    shown.ratio),
                StringUtils::Format("{:.2f}", shown.factor));
  // (the reasons of the reading of the level 5 block that say the video has none of its own)
  static const char* const noData[] = {dvbridge_l5_no_block, dvbridge_l5_unreadable, nullptr};
  using ACTIVEAREA::Why;
  switch (ACTIVEAREA::WhyOf(shown.off, noData))
  {
    case Why::NONE:
    case Why::SETTING:
      return "";
    case Why::NO_DATA:
      return EstuaryWord(54282, "Not used: no level 5 data in this video");
    case Why::MEASURED:
      return EstuaryWord(54290, "Not used: a measurement found picture in the bars");
    case Why::WHOLE:
      return EstuaryWord(54284, "Not needed: the picture has no black bars");
    case Why::SMALL:
      return EstuaryWord(54289, "Not used: the active area is under 40 % of the picture");
    case Why::NOT_LARGER:
      return EstuaryWord(54285, "Not needed: the screen already shows it as large as it can");
    case Why::VIEW_MODE:
      return EstuaryWord(54286, "Not used: the view mode is not Normal");
    case Why::MENU:
      return EstuaryWord(54287, "Not used while a disc menu is shown");
    case Why::THREE_D:
      return EstuaryWord(54288, "Not used: the video is 3D or rotated");
    case Why::WAITING:
      return EstuaryWord(54291, "Waiting for the next picture");
    case Why::NO_BARS:
      return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(66865);
    case Why::AS_IT_IS:
      return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(66864);
    case Why::NO_FIT:
      break;
  }
  return EstuaryWord(54283, "Not used: the level 5 data do not fit the picture");
}

// Hades: hades.dv.l1 as the player information writes it large, each figure under its name (nits)
void LightFigures(std::map<std::string, std::string>& info,
                  double black,
                  double average,
                  double peak)
{
  info["hades.dv.l1black"] = StringUtils::Format("{:.4f}", black);
  info["hades.dv.l1average"] = StringUtils::Format("{:.0f}", average);
  info["hades.dv.l1peak"] = StringUtils::Format("{:.0f}", peak);
}

// Hades: the values of the player information that are lit when they change (the Dolby Vision
// metadata, the output, the colour of the picture, the audio format): not the counters that move
// with every beat (the last 10 s, the GPU, the memory, the bit rates), which would be lit for ever
bool InfoFlashKey(const std::string& key)
{
  static const char* const prefixes[] = {
      "hades.dv.l",      "hades.dv.source", "hades.dv.blocks", "hades.dv.sent",
      "hades.dv.notsent", "hades.dv.cm",     "hades.dv.layers", "hades.dv.state",
      "hades.dv.reason", "hades.dv.transport", "hades.dv.signal", "hades.dv.display",
      "hades.out.",      "hades.audio.",    "hades.video.",    "hades.src.",
      "hades.dv.brighter"};
  if (key == "hades.dv.l1changes" || key == "hades.audio.bitrate" || key == "hades.video.bitrate" ||
      key == "hades.video.avgbitrate" || key == "hades.audio.srcrate" ||
      key == "hades.audio.srcbits")
    return false;
  for (const char* prefix : prefixes)
    if (key.compare(0, std::strlen(prefix), prefix) == 0)
      return true;
  return false;
}
} // namespace

void CWinSystemGbmGLESContext::TellHdmi14bStart() const
{
  const auto* mode = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
  const unsigned int vic = mode ? COutputHandover::Hdmi14bVic(*mode) : 0;
  CLog::Log(LOGINFO,
            "DVBridge: native Dolby Vision goes out with the older signalling, the HDMI 1.4b "
            "vendor InfoFrame ({}, {}), because \"Dolby Vision for older TVs (HDMI 1.4b)\" is on "
            "(System > Dolby Vision) and the display asks for it. Whether the TV takes it "
            "cannot be checked from here: if the TV shows wrong colours, turn that setting off",
            vic ? StringUtils::Format("HDMI_VIC {}", vic) : std::string("no HDMI_VIC in this mode"),
            m_outputHandover.HeldDriver() == COutputHandover::Driver::NVIDIA_DRM
                ? "given to nvidia-drm"
                : "made by the kernel");
}

std::string CWinSystemGbmGLESContext::OutputHDRType(bool nativeDV, bool convertedPlus)
{
  return CHDROutputRead::HdrType(nativeDV, ReadOutputEotf(), HDR10PlusQueued() || convertedPlus);
}

void CWinSystemGbmGLESContext::PublishDVInfo(bool force)
{
  const auto now = std::chrono::steady_clock::now();
  // A forced update can shift the two clocks. Bring the next output
  // update forward once when the first reader arrives, so it sees fresh
  // details on the same frame that observed the request. Further readers
  // share that clock and never advance it.
  if (!force && now - m_dvPublishTime < std::chrono::milliseconds(500))
  {
    if (m_checkRunning.Value() || !PlayerInfoRequested(m_checkRunning, now))
    {
      PublishPlayerInfo();
      return;
    }
  }
  m_dvPublishTime = now;
  auto* gui = CServiceBroker::GetGUI();
  CGUIWindow* home = gui ? gui->GetWindowManager().GetWindow(WINDOW_HOME) : nullptr;
  if (!home)
  {
    if (!force)
      PublishPlayerInfo();
    return;
  }
  // A new or cleared Home has none of the values remembered by the publishers.
  const uint64_t epoch = home->PlayerInfoEpoch();
  if (epoch != m_outputHomeEpoch)
  {
    m_outputHomeEpoch = epoch;
    m_dvPublished.clear();
    m_playIdPublished.clear();
    m_playStatePublished.clear();
    m_displayDeclaresGen.fetch_add(1, std::memory_order_relaxed);
  }
  // Hades: ... and what the display declares, for every skin (hades.tv.*)
  PublishDisplayDeclares();
  // Hades: ... and what the output sends is asked as soon as it is another one, so that it is
  // known when the page opens and when the playback summary is worked out
  OutputSaid(false);

  // Every key is always set, empty when it does not apply, so that stale values are cleared.
  // (Hades: HDR over the tunnel is the HDR10 or HLG it carries, not Dolby Vision)
  const bool tunnel = m_outputHandover.HeldHdr10Tunnel();
  const bool native =
      KODI::WINDOWING::GBM::HDR10_TUNNEL::InfoNativeDolbyVision(m_dvSignalling, tunnel);
  // A recent copy can already be obsolete after a seek, a fallback or a new movie.
  const bool converted = !native && !tunnel && m_dvConvertBridge &&
                         m_dvConvertShown != std::chrono::steady_clock::time_point{} &&
                         now - m_dvConvertShown < std::chrono::seconds(1) &&
                         m_dvConvertBridge->CopiedDVPicture();
  const bool convertedSdr = converted && m_dvConvertMapping.target == DVBRIDGE_HDR10_TARGET_SDR;
  // Hades: nothing of the output stands in the way and the picture asks for native output: it
  // is a view setting that keeps it on the ordinary one
  std::string reason = native ? "" : NativeDVOutputReason();
  // Hades: the user chose another output for this video in the video settings of the player (the
  // mode may then be one that cannot carry native output: that is not the reason)
  if (!native && (reason.empty() || reason == "mode" || reason == "refresh") &&
      !DVBRIDGE::NativeAllowed(DVBRIDGE::GetOutputChoice()))
    reason = "choice";
  // Hades: ... or its own HDR10+ was chosen over its Dolby Vision (videoscreen.hadesdualhdr, or the
  // choice of the video)
  if (!native && g_dvStreamHdr10PlusWins &&
      (reason.empty() || reason == "mode" || reason == "refresh" || reason == "choice"))
    reason = "dualhdr";
  // Hades: the pictures of the stream do not come from VAAPI, which native output needs (VAAPI is
  // off in the settings, or could not decode it): the renderer cannot draw them natively, and the
  // mode may then be one that cannot carry native output, also by a refresh rate that is fixed
  // (that is not the reason either)
  if (!native && (reason.empty() || reason == "mode" || reason == "refresh"))
  {
    if (const char* decoder = DVBRIDGE::DecoderShortfallCode(DVBRIDGE::DecoderShortfallNow());
        *decoder)
      reason = decoder;
  }
  // Hades: its base layer is in HLG and the RPU of its pictures does not declare its HDR picture in
  // SMPTE ST 2084: nothing says how such a picture is composed, and it plays as Kodi plays HLG
  // (VideoPicture::doviBaseRefused; the mode may be one that cannot carry native output: that is
  // not the reason)
  if (!native && (reason.empty() || reason == "mode" || reason == "refresh") &&
      DVBRIDGE::BaseLayerRefusedNow())
    reason = "hlgbase";
  // Hades: its pictures come without their metadata (RPU) for now: the ordinary output until they are back
  if (!native && (reason.empty() || reason == "mode" || reason == "refresh") &&
      DVBRIDGE::MetadataMissingNow())
    reason = "rpu";
  // Hades: a 3D film that plays one view, whose profile goes out natively only once it was tried with this
  // display (DVBRIDGE::NativeProfile())
  if (!native && (reason.empty() || reason == "mode" || reason == "refresh") &&
      g_dvStreamProfile == 20 && !SendsDVProfile20())
    reason = "profile20";
  if (!native && reason.empty() && m_dvViewKeepsOrdinary)
    reason = "view";
  // Hades: ... or the window split between the eyes (KODI::UTILS::STEREO3D::NativeOutputTakes())
  if (!native && reason.empty() && m_dvSplitKeepsOrdinary)
    reason = "split";
  // Hades: a 3D video never goes out as native Dolby Vision, whatever the display takes: that is
  // the reason, but where Dolby Vision is turned off in the settings (StreamIs3D())
  if (!native && reason != "settings" && DVBRIDGE::StreamIs3D() && g_dvStreamProfile != 0)
    reason = "stereo";
  // Hades: a trial (RunDVTrial()) waits for native output, and says why not
  if (DV_TRIAL::IsNative(m_dvTrial.load(std::memory_order_acquire)) && !native &&
      !reason.empty())
    NoteDVTrial(false, reason);
  // Hades: Dolby Vision for the menus (CDVMenus): this video took the output from them (dv), it is an SDR video
  // that goes out with them (sdrdv: videoscreen.hadesdvsdrvideo; sdrhdr: expanded to HDR,
  // videoscreen.hadesdvsdrexpand), they were in Dolby Vision before it and it goes out in its own format (own), or
  // they were not (sdr); nothing while the setting is off
  const std::string menus = !DVMenusSetting()                                  ? ""
                            : native && m_dvFromMenus                          ? "dv"
                            : !native && m_dvMenusSdr && m_dvMenusSdrExpanded  ? "sdrhdr"
                            : !native && m_dvMenusSdr                          ? "sdrdv"
                            : !native && m_dvMenusVideo.load() == 2            ? "own"
                                                                               : "sdr";
  // Older skins show a row for every nonempty mode and have no label for an unknown
  // interface. Leave the mode empty. Report it in the reason and keep the block version
  // in the display properties. A different reason, such as the user's choice, takes priority.
  std::string dvDisplay = DisplayDolbyVisionSupport();
  if (dvDisplay == "unread")
  {
    dvDisplay.clear();
    if (reason == "display" || reason == "legacy")
      reason = "unread";
  }
  std::map<std::string, std::string> info{
      {"hades.dv.menus", menus},
      {"hades.dv.state", native         ? "native"
                         : convertedSdr ? "sdr"
                         : converted    ? "hdr10"
                                        : ""},
      {"hades.dv.reason", reason},
      {"hades.dv.display", std::move(dvDisplay)},
      {"hades.dv.layers", ""},
      {"hades.dv.cm", ""},
      {"hades.dv.l1", ""},
      {"hades.dv.l2", ""},
      {"hades.dv.l5", ""},
      {"hades.dv.l6", ""},
      {"hades.dv.mode", ""},
      {"hades.dv.shown", ""},
      {"hades.dv.notshown", ""},
      {"hades.dv.gap", ""},
      {"hades.dv.l1changes", ""},
      {"hades.dv.fel", ""},
      {"hades.dv.gpu", ""},
      {"hades.dv.headroom", ""},
      // Hades: ... of the film alone, without this page or any menu over it
      {"hades.dv.gpufilm", ""},
      {"hades.dv.headroomfilm", ""},
      {"hades.dv.path", ""},
      {"hades.dv.ahead", ""},
      {"hades.dv.step", ""},
      {"hades.dv.guiround", ""},
      {"hades.dv.guistep", ""},
      {"hades.dv.passes", ""},
      // Hades: for the overview page of the player information
      {"hades.dv.l1black", ""},
      {"hades.dv.l1average", ""},
      {"hades.dv.l1peak", ""},
      {"hades.dv.l1pq", ""},
      {"hades.dv.l1trimmed", ""},
      {"hades.dv.source", ""},
      {"hades.dv.sourceblack", ""},
      {"hades.dv.sourcepeak", ""},
      {"hades.dv.l2targets", ""},
      {"hades.dv.blocks", ""},
      {"hades.dv.sent", ""},
      {"hades.dv.notsent", ""},
      {"hades.dv.l5sent", ""},
      {"hades.dv.l5origin", ""},
      {"hades.dv.depth", ""},
      {"hades.dv.depthformat", ""},
      {"hades.dv.depthwhy", ""},
      {"hades.dv.transport", ""},
      {"hades.dv.signal", ""},
      {"hades.dv.cmsent", ""},
      {"hades.dv.vsif", ""},
      {"hades.dv.composer", ""},
      // Hades: the levels of the metadata that the page of the Dolby Vision metadata shows
      {"hades.dv.l3", ""},
      {"hades.dv.l4", ""},
      {"hades.dv.l8", ""},
      {"hades.dv.l9", ""},
      {"hades.dv.l10", ""},
      {"hades.dv.l11", ""},
      {"hades.dv.l254", ""},
      {"hades.dv.l255", ""},
      {"hades.dv.lvhead", ""},
      {"hades.dv.lvfile", ""},
      {"hades.dv.lvused", ""},
      {"hades.dv.lvsent", ""},
      {"hades.dv.composebits", ""},
      {"hades.dv.composeout", ""},
      {"hades.dv.composemaps", ""},
      {"hades.dv.trims", ""},
      {"hades.dv.brighter", ""},
      {"hades.dv.origin", ""},
      {"hades.dv.hdr10plus", ""},
      // Hades: the video stream, for the labels named as in the CoreELEC builds
      // (Player.Process(video.dovi.profile)... guilib/guiinfo/CoreELECLabels.h)
      {"hades.src.hdrtype", ""},
      {"hades.src.dv", ""},
      // Hades: what the display is sent, for skins (Player.Process(videooutputhdrtype)): native
      // Dolby Vision, or the EOTF of the HDR metadata that the driver holds for the output (the
      // blob of HDR_OUTPUT_METADATA, read once for each id: ReadOutputEotf()), with HDR10+ where
      // its metadata go with it; and that EOTF as it is (Player.Process(videooutputeotf): sdr,
      // hdrgamma, pq, hlg; empty where the driver does not say)
      {"hades.out.hdrtype", OutputHDRType(native, converted && !convertedSdr && m_dvPlusSending)},
      {"hades.out.eotf", CHDROutputRead::Label(ReadOutputEotf())}};
  for (const auto& row : LEVEL_CELLS)
    for (const char* key : row)
      info.emplace(key, "");
  // Hades: what the video stream is (COREELEC::StreamHdrName()), and its Dolby Vision configuration
  // record where that is its own, not made by Hades of its HDR10+ metadata or measured from its
  // picture (COREELEC::FormatStreamDV()); nothing before its video stream is opened. (Hades: and,
  // where the stream says nothing of HDR, what its decoded picture is: SourceHdrType()). Hades: while
  // a video plays: after it, what it was is no value of now, and a skin could not tell whose it is
  // (the playback summary says whose its own values are: PublishPlaybackSummary())
  if (const auto videoPlayer = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
      videoPlayer && videoPlayer->IsPlayingVideo())
  {
    const int decodedTransfer = GetSourceColour().transfer;
    std::unique_lock lock(g_dvStreamLabelsLock);
    // (Hades: an HLG stream sent as Dolby Vision is named as the HLG it is: StreamHdrName())
    info["hades.src.hdrtype"] = KODI::UTILS::PLAYERINFO::SourceHdrType(
        KODI::GUILIB::GUIINFO::COREELEC::StreamHdrName(g_dvStreamHdr, g_dvStreamOrigin,
                                                       HDR10PlusInVideo()),
        g_dvStreamRecord.profile, decodedTransfer, HDR10PlusInVideo());
    if (info["hades.src.hdrtype"] == "dolbyvision" && g_dvStreamRecord.profile != 0)
      info["hades.src.dv"] = KODI::GUILIB::GUIINFO::COREELEC::FormatStreamDV(g_dvStreamRecord);
  }
  // Hades: a picture rebuilt as HDR10 goes out with HDR10+ metadata measured from it
  // (DVConversionHDR10Plus())
  if (converted && !convertedSdr && m_dvPlusSending)
    info["hades.dv.hdr10plus"] = "yes";
  // Hades: the depth at which a picture rebuilt as HDR10 leaves, where the driver answered, and
  // the format, where it said it (ProbeOutputDepth()); not asked of one mapped to SDR
  if (converted && !convertedSdr)
  {
    const DVDepth depth = m_outDepth;
    DVBRIDGE::LINK::Format link;
    {
      std::unique_lock lock(m_outLinkLock);
      link = m_outLink;
    }
    if (link.Known() && (depth == DVDepth::DEEP || depth == DVDepth::EIGHT))
    {
      info["hades.dv.depth"] = std::to_string(link.bpc);
      info["hades.dv.depthformat"] = DVBRIDGE::LINK::DisplayName(link.format);
    }
    // Hades: nvidia-drm said the depth (NV_OUTPUT_BPC), without the format
    else if (const unsigned int nvidiaBpc = m_outNvidiaBpc;
             nvidiaBpc && (depth == DVDepth::DEEP || depth == DVDepth::EIGHT))
      info["hades.dv.depth"] = std::to_string(nvidiaBpc);
    else
      info["hades.dv.depth"] = depth == DVDepth::DEEP ? "10" : depth == DVDepth::EIGHT ? "8" : "";
    if (depth == DVDepth::EIGHT)
      info["hades.dv.depthwhy"] = HDRShallowWhy();
  }
  // Hades: a picture converted to HDR10 or SDR has the light of its scene too
  if (converted && m_convertLight[0] >= 0)
  {
    const auto& l1 = m_convertLight; // (min, max, avg)
    info["hades.dv.l1"] = StringUtils::Format("{:.4f} / {:.0f} / {:.0f}", PQToNits(l1[0]),
                                              PQToNits(l1[2]), PQToNits(l1[1]));
    LightFigures(info, PQToNits(l1[0]), PQToNits(l1[2]), PQToNits(l1[1]));
    info["hades.dv.l1pq"] = StringUtils::Format("{} / {} / {}", l1[0], l1[2], l1[1]);
  }
  if (native && m_dvBridge && m_dvBridge->GetPresentedDetail().valid)
  {
    const auto& d = m_dvBridge->GetPresentedDetail();
    info["hades.dv.layers"] = d.fel                ? "FEL"
                              : d.felWithoutLayer  ? "FELGAP"
                              : d.layerNotDecoded  ? "MELSKIP"
                              : d.enhancement      ? "MEL"
                                                   : "BL";
    info["hades.dv.cm"] = d.cm4 ? "4.0" : "2.9";
    // Hades: the v4.0 part was left out for a display of display management 2 or 3
    if (d.cm29For)
      info["hades.dv.cmsent"] = std::to_string(d.cm29For);
    // ... or because it cannot be carried in this stream
    else if (d.cm40Dropped)
      info["hades.dv.cmsent"] = "v29";
    // ... or by the setting (videoscreen.hadesdvcm40); or the default v4.0 part added by it
    else if (d.cm29Set)
      info["hades.dv.cmsent"] = "v29set";
    else if (d.cm40Added)
      info["hades.dv.cmsent"] = d.cm40AutoNoTrims ? "v40auto2" : d.cm40Auto ? "v40auto" : "v40added";
    // Hades: the metadata are made from the video's HDR10+ metadata (videoscreen.hadesdvfromhdr10plusmode),
    // or measured from the picture (videoscreen.hadesdvfromhdr10)
    // (Hades: ... or measured in place of the stream's own, as the user chose for the video)
    const int origin = g_dvStreamOrigin ? g_dvStreamOrigin.load()
                       : DVBRIDGE::MeasuredInPlaceOfOwn(DVBRIDGE::GetOutputChoice(),
                                                        g_dvStreamProfile,
                                                        g_dvStreamCompatibility, true)
                           ? 2
                           : 0;
    // (Hades: measured because this output cannot send HDR10: DVBRIDGE::Hdr10AsDolbyVision())
    // (Hades: made from HDR10+, and in Low-Latency mapped by the tone curve of the picture's HDR10+ metadata;
    // or given that curve, which maps nothing: the display holds the scene)
    if (origin)
      info["hades.dv.origin"] = origin == 3   ? "measuredhlg"
                                : origin == 2 ? (g_dvHdr10Needed ? "measuredauto" : "measured")
                                : d.hdr10PlusFits  ? "hdr10plusfits"
                                : d.hdr10PlusCurve ? "hdr10pluscurve"
                                                   : "hdr10plus";
    if (d.l1[0] >= 0)
    {
      info["hades.dv.l1"] = StringUtils::Format("{:.4f} / {:.0f} / {:.0f}", PQToNits(d.l1[0]),
                                                PQToNits(d.l1[1]), PQToNits(d.l1[2]));
      LightFigures(info, PQToNits(d.l1[0]), PQToNits(d.l1[1]), PQToNits(d.l1[2]));
    }
    // (Hades: ... and what the trims of level 3 make of it, where they change it)
    if (d.l1Trimmed[0] >= 0.0f)
      info["hades.dv.l1trimmed"] = StringUtils::Format(
          "{:.4f} / {:.0f} / {:.0f}", dvbridge_dv_pq_nits(static_cast<double>(d.l1Trimmed[0])),
          dvbridge_dv_pq_nits(static_cast<double>(d.l1Trimmed[1])),
          dvbridge_dv_pq_nits(static_cast<double>(d.l1Trimmed[2])));
    info["hades.dv.l2"] = std::to_string(d.l2Trims);
    if (d.l5[0] >= 0)
      info["hades.dv.l5"] =
          StringUtils::Format("{} / {} / {} / {}", d.l5[0], d.l5[1], d.l5[2], d.l5[3]);
    // (Hades: its MaxCLL / MaxFALL, where 0 is not given: LightLevelsText())
    if (d.l6[0] >= 0)
      info["hades.dv.l6"] = KODI::UTILS::PLAYERINFO::LightLevelsText(
          static_cast<unsigned int>(d.l6[0]), static_cast<unsigned int>(std::max(d.l6[1], 0)),
          EstuaryWord(51834, "not given"));
    // Hades: the same L1 as the 12-bit PQ codes of the RPU; the source display of the RPU (min /
    // max nits); the targets of its L2 trims; its blocks and, as the display is sent them, the
    // blocks of the metadata of the frame. (Hades: the labels named as in the CoreELEC builds read
    // hades.dv.l1pq as it is written here, "min / avg / max": COREELEC::Value())
    if (d.l1[0] >= 0)
      info["hades.dv.l1pq"] = StringUtils::Format("{} / {} / {}", d.l1[0], d.l1[1], d.l1[2]);
    if (d.source[0] >= 0)
    {
      info["hades.dv.source"] = StringUtils::Format("{:.4f} / {:.0f}", PQToNits(d.source[0]),
                                                    PQToNits(d.source[1]));
      info["hades.dv.sourceblack"] = StringUtils::Format("{:.4f}", PQToNits(d.source[0]));
      info["hades.dv.sourcepeak"] = StringUtils::Format("{:.0f}", PQToNits(d.source[1]));
    }
    std::string targets;
    const int trims = std::min(d.l2Trims, static_cast<int>(CDVBridgeGLES::PresentedDetail::MAX_BLOCKS));
    for (int i = 0; i < trims; ++i)
      targets += StringUtils::Format("{}{:.0f}", i ? ", " : "", PQToNits(d.l2Targets[i]));
    info["hades.dv.l2targets"] = targets;
    const auto rpu = CountLevels(d.levels, d.levelCount);
    info["hades.dv.blocks"] = DescribeLevels(rpu);
    // Hades: the RPU has trims that the display is not sent, as the settings say
    // (videoscreen.hadesdvnotrims; or brighter than mastered took the scene up, videoscreen.hadesdvbrighter)
    if ((!m_dvEngine.trims || d.brighter[0] >= 0) && (rpu.count(2) || rpu.count(8)))
      info["hades.dv.trims"] = "out";
    // Hades: brighter than mastered took the scene up (videoscreen.hadesdvbrighter): its brightest as mastered and
    // the level 1 maximum sent in its place
    if (d.brighter[0] >= 0)
      info["hades.dv.brighter"] =
          StringUtils::Format("{:.0f} / {:.0f}", PQToNits(d.brighter[0]), PQToNits(d.brighter[1]));
    if (d.sentCount >= 0)
    {
      const auto sent = CountLevels(d.sent, static_cast<unsigned int>(d.sentCount));
      info["hades.dv.sent"] = DescribeLevels(sent);
      // what of the RPU the display is not sent, the one against the other (the serializer
      // leaves out L6, the static fallback, L255, the encoder's own data, and the blocks of the
      // levels that CCM 001 reserves, which a display ignores); "none" when it is sent all of it
      std::map<unsigned int, unsigned int> held;
      for (const auto& [level, count] : rpu)
      {
        const auto it = sent.find(level);
        const unsigned int out = it == sent.end() ? 0 : it->second;
        if (count > out)
          held[level] = count - out;
      }
      info["hades.dv.notsent"] = held.empty() ? "none" : DescribeLevels(held);
      info["hades.dv.l5sent"] = StringUtils::Format("{} / {} / {} / {}", d.sentL5[0],
                                                    d.sentL5[1], d.sentL5[2], d.sentL5[3]);
      // the active area that the display is sent: from the RPU's L5, or made from the place of
      // the picture when the RPU has none
      info["hades.dv.l5origin"] = d.sentL5Drawn ? "drawn" : d.l5[0] >= 0 ? "rpu" : "picture";
      // Hades: ... or none, where the RPU has none and the picture fills the raster
      // (dvbridge_dv_made_area()): the row "L5 sent" says "none"
      if (d.sentL5[0] < 0)
      {
        info["hades.dv.l5sent"] = EstuaryWord(51838, "none");
        info["hades.dv.l5origin"] = "rpu";
      }
    }
    // Hades: and what every level of the RPU says, with the table of the levels (the page of the
    // Dolby Vision metadata of the player information). Low-Latency (transport 3) is mapped to the
    // display by Hades, from HLG with nothing to map where an HLG video is sent so (origin 3).
    using KODI::UTILS::PLAYERINFO::LevelPath;
    const LevelPath path = d.transport != 3 ? LevelPath::NATIVE
                           : origin == 3    ? LevelPath::LOW_LATENCY_HLG
                                            : LevelPath::LOW_LATENCY;
    // (level 2: sent to the display on native output; in Low-Latency, its trim pass drawn by the
    // mapping that Hades took: TakeDVLowLatencyMapping())
    PublishLevelValues(
        info, d.levelDetail, std::vector<int>(d.sent, d.sent + (d.sentCount > 0 ? d.sentCount : 0)),
        d.sentCount >= 0, path,
        path == LevelPath::NATIVE ? m_dvEngine.trims
                                  : m_dvLowLatencyMappingSet && m_dvLowLatencyMapping.trims);
    // Hades: how the picture was composed, where it was not as CCM 001 composes it
    if (d.composed == DVBRIDGE_COMPOSED_RESHAPING)
      info["hades.dv.composer"] = "reshaping";
    // Hades: how the signal is sent
    info["hades.dv.transport"] = d.transport == 0   ? "source"
                                 : d.transport == 1 ? "bt2020"
                                 : d.transport == 2 ? "fallback"
                                 : d.transport == 3 ? "lowlatency"
                                                    : "";
    if (d.transport == 0)
      info["hades.dv.signal"] = d.ipt                   ? "ipt"
                                : d.signalColorSpace == 2 ? "ictcp"
                                                          : "ycbcr";
    // Hades: the older signalling, the HDMI 1.4b vendor InfoFrame, in place of the Dolby one
    if (m_outputHandover.HeldHdmi14b())
      info["hades.dv.vsif"] = "hdmi14b";
  }
  if (converted)
  {
    info["hades.dv.layers"] = m_dvConvertBridge->ConversionLayers();
    // (Hades: the levels of the RPU of the picture rebuilt; what the display is sent is not read.
    // As mastered, or mapped to the display or to SDR with the trim pass of the mapping that the
    // renderer took: TakeDVConversionMapping())
    using KODI::UTILS::PLAYERINFO::LevelPath;
    const bool mapped = m_dvConvertMapping.enabled;
    PublishLevelValues(info, m_dvConvertBridge->ConversionLevels(), {}, false,
                       !mapped        ? LevelPath::AS_MASTERED
                       : convertedSdr ? LevelPath::MAPPED_SDR
                                      : LevelPath::MAPPED_HDR10,
                       mapped && m_dvConvertMapping.trims);
  }
  if (native || converted)
  {
    if (const auto* mode = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
        mode && mode->htotal && mode->vtotal)
      info["hades.dv.mode"] = ShownModeTextOf(*mode, *this);
    if (native && m_dvLastWindow.valid)
    {
      info["hades.dv.shown"] = std::to_string(m_dvLastWindow.shown);
      info["hades.dv.notshown"] = std::to_string(m_dvLastWindow.notShown);
      info["hades.dv.gap"] = StringUtils::Format("{:.0f}", m_dvLastWindow.gapMaxMs);
      info["hades.dv.l1changes"] = std::to_string(m_dvLastWindow.l1Changes);
      // FEL presentations of the last 10 s with the residual reconstructed, of all FEL ones
      if (const unsigned int all = m_dvLastWindow.fel + m_dvLastWindow.felWithoutLayer)
        info["hades.dv.fel"] = StringUtils::Format("{} / {}", m_dvLastWindow.fel, all);
      // The average GPU time of a frame in the last 10 s (of all that were drawn: those with GUI
      // elements, this information among them, too; a picture kept on the screen is not drawn
      // again), and what it leaves of a refresh period
      if (m_dvLastWindow.gpuMs >= 0)
      {
        info["hades.dv.gpu"] = StringUtils::Format("{:.1f}", m_dvLastWindow.gpuMs);
        // Hades: and the passes that took the most of it (one frame in PASS_SAMPLE_EVERY timed)
        info["hades.dv.passes"] = m_dvLastWindow.passes;
        if (m_dvLastWindow.periodMs > 0)
        {
          const double headroom = m_dvLastWindow.periodMs - m_dvLastWindow.gpuMs;
          info["hades.dv.headroom"] =
              StringUtils::Format("{:.1f}", std::abs(headroom) < 0.05 ? 0.0 : headroom);
        }
      }
      // Hades: ... and that of the film alone, as it was before this page was over it: what says whether
      // the graphics card keeps up with it, as the page costs time of its own while it is looked at
      if (m_dvLastWindow.gpuFilmMs >= 0)
      {
        info["hades.dv.gpufilm"] = StringUtils::Format("{:.1f}", m_dvLastWindow.gpuFilmMs);
        if (m_dvLastWindow.periodMs > 0)
        {
          const double headroom = m_dvLastWindow.periodMs - m_dvLastWindow.gpuFilmMs;
          info["hades.dv.headroomfilm"] =
              StringUtils::Format("{:.1f}", std::abs(headroom) < 0.05 ? 0.0 : headroom);
        }
      }
    }
    if (native)
    {
      // How the frames are drawn: the way of the last one without GUI elements, whether they
      // are presented a frame ahead, and their fidelity step-down level. Hades: that of the frames
      // without GUI elements of the format of the last frame; and, where the last frame (with GUI
      // elements: this page is one) was drawn at another one (CDVGuiStep), that one too
      if (m_dvPlainDirect >= 0)
        info["hades.dv.path"] = m_dvPlainDirect ? "direct" : "composed";
      info["hades.dv.ahead"] = m_dvAheadShown ? "yes" : "no";
      info["hades.dv.step"] = std::to_string(m_dvStepBase);
      if (m_dvStepLevel != m_dvStepBase)
        info["hades.dv.guistep"] = std::to_string(m_dvStepLevel);
      // Hades: the last frame (with GUI elements: this page is one) was drawn with the simplified
      // rounding under the GUI (CDVGuiLevel, level 2)
      if (m_dvGuiDrawn == 2)
        info["hades.dv.guiround"] = "yes";
    }
  }
  // Hades: ... and those of the pictures that the conversion bridge drew (Dolby Vision converted, HDR10
  // adapted to the display, the upscaler), from their last window (ConversionPassTimes())
  if (!native && m_dvConvertBridge && now - m_convPassesAt < std::chrono::seconds(12))
    info["hades.dv.passes"] = m_convPasses;
  // A scene change can coincide with opening or closing the dialog. Share
  // one visibility check between the two publications in a regular frame.
  const bool page = force ? m_playerInfoPage : PlayerInfoPageVisible(gui->GetWindowManager());
  std::optional<uint64_t> outputEpoch;
  for (const auto& [key, value] : info)
  {
    auto& published = m_dvPublished[key];
    if (published != value)
    {
      if (m_playerInfoShown && !outputEpoch)
        outputEpoch = home->PausePlayerInfo();
      // (Hades: a value of the page that changes while it is open is lit for a moment)
      if (page && InfoFlashKey(key))
        m_infoFlash.Observe(key, published, value, now);
      home->SetProperty(key, value);
      published = value;
    }
  }
  if (outputEpoch && *outputEpoch)
    home->FinishPlayerInfo(*outputEpoch, false);
  // Details use the source and output just published. Complete them before
  // the summary can withdraw a stopped or changing video. An out-of-band
  // update must still interrupt the sample without issuing fresh details.
  if (!force)
    PublishPlayerInfo(false, page);
  // Hades: the kind of signal, for the picture mode of a projector (network/ProjectorFeed.h); a
  // connector without HDR_OUTPUT_METADATA cannot send HDR: it sends SDR (an unreadable blob says
  // nothing)
  {
    const RenderStereoMode stereo = GetGfxContext().GetStereoMode();
    std::string output = info["hades.out.hdrtype"];
    if (output.empty() && ReadOutputEotf() == CHDROutputRead::Eotf::NO_PROPERTY)
      output = "sdr";
    // (Hades: and the mode of the output, whose change also starts the projector's wait: the refresh
    // rate of a video is set once its first picture is decoded, after the video has begun)
    PROJECTOR::FeedSignal(info["hades.src.hdrtype"], output,
                          stereo != RenderStereoMode::OFF && stereo != RenderStereoMode::MONO,
                          StringUtils::Format("{}x{}@{:.3f}", m_nWidth, m_nHeight, m_fRefreshRate));
    // (Hades: and a 3D picture that the display is told nothing of, for a projector that is switched to it: not one
    // with each eye whole, which no projector takes for 3D)
    const STEREO::Shown shown = StereoOutputShown();
    PROJECTOR::FeedUntoldStereo(KODI::GUILIB::STEREO_OUTPUT::WholeEyesFrame(m_nWidth, m_nHeight)
                                    ? PROJECTOR::UntoldStereo::NONE
                                : shown == STEREO::Shown::SIDE_BY_SIDE_UNTOLD ? PROJECTOR::UntoldStereo::SIDE_BY_SIDE
                                : shown == STEREO::Shown::OVER_UNDER_UNTOLD ? PROJECTOR::UntoldStereo::TOP_AND_BOTTOM
                                                                            : PROJECTOR::UntoldStereo::NONE);
    m_outputSent = std::move(output);
  }
  AnnouncePlaybackMode(info);
  // Hades: ... what arrives from the source and what happened to the video, page or no page
  if (!force)
    WatchPlayback(info, now);
  // Hades: the playback summary, looked at with these values (twice a second at most, and at once
  // where a change of the output forces them)
  PublishPlaybackSummary(info, now);
  // Hades: ... and the lines of the log about the output around a video, which go by it
  if (!force)
    LogOutputAround(now);
}

void CWinSystemGbmGLESContext::PublishPlaybackSummary(const std::map<std::string, std::string>& info,
                                                      std::chrono::steady_clock::time_point now)
{
  namespace SUM = KODI::UTILS::PLAYBACK_SUMMARY;
  auto* gui = CServiceBroker::GetGUI();
  CGUIWindow* home = gui ? gui->GetWindowManager().GetWindow(WINDOW_HOME) : nullptr;
  if (!home)
    return;
  const auto value = [&info](const char* key)
  {
    const auto it = info.find(key);
    return it == info.end() ? std::string() : it->second;
  };
  // What the summary is decided on: what is held in memory, nothing asked of the kernel or the card.
  // The picture: its badge (the layers as the badge names them, so that a FEL whose layer is missing
  // for a moment changes nothing), what the display is sent and how, the mode as it is set (not the
  // rate of the flips that VRR measures) and the 3D output; and what settles by itself after the
  // video has begun, with none of that changing (below). The sound: what the sink of the audio
  // engine was opened with, and the stream that plays, as its decoder says it.
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  SUM::Facts facts;
  facts.playing = player && player->IsPlayingVideo();
  KODI::UTILS::START_BADGES::Badges badges;
  if (facts.playing)
  {
    facts.video = DVBRIDGE::VideoNumber();
    int profile = 0, level = 0, compat = 0;
    std::sscanf(value("hades.src.dv").c_str(), "%d %d %d", &profile, &level, &compat);
    std::string mode;
    if (const auto* selected = m_DRM ? m_DRM->GetSelectedMode() : nullptr)
      mode = StringUtils::Format("{}x{} {} {}x{} {}", selected->hdisplay, selected->vdisplay,
                                 selected->clock, selected->htotal, selected->vtotal,
                                 selected->flags);
    facts.picture = SUM::Join(
        KODI::UTILS::PLAYERINFO::VideoBadge(value("hades.src.hdrtype"), HDR10PlusInVideo(),
                                            profile, compat, value("hades.dv.layers")),
        value("hades.out.hdrtype"), value("hades.out.eotf"), value("hades.dv.state"), mode,
        std::to_string(static_cast<int>(GetGfxContext().GetStereoMode())));
    // (... and what settles by itself once the video has begun, each a value of the summary: what
    // became of VRR, which the first seconds of the video at its own rate measure (up to 5 s,
    // VRR_VIDEO::CStartCheck) and whose measured rate the mode row then says; HDR10 adapted to the
    // display, its decision and whether a picture of it was drawn in the last second (the "no" of
    // hades.out.adapt); the HDR10+ of the frames; what the 3D output goes out as, which the renderer
    // says; and the size of the video, which a stream can change)
    auto& cache = CServiceBroker::GetDataCacheCore();
    std::string adapt;
    if (const HDR10_ADAPT::CState::Snapshot snapshot = m_hdr10Adapt.Read(); snapshot.ready)
    {
      const int64_t nowNs =
          std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
      const bool drawn = snapshot.decision.verdict != HDR10_ADAPT::Verdict::ADAPTED ||
                         nowNs - m_hdr10AdaptShownNs.load(std::memory_order_relaxed) <= 1000000000;
      adapt = StringUtils::Format("{} {} {} {:.0f} {:.0f}",
                                  static_cast<int>(snapshot.decision.verdict),
                                  static_cast<int>(snapshot.mode), drawn,
                                  snapshot.decision.sourcePeak, snapshot.decision.displayPeak);
    }
    facts.picture += SUM::Join(
        std::to_string(static_cast<int>(VrrVideoApplied())), std::to_string(VrrVideoMultiple()),
        VrrVideoMeasuredHz() > 0.0 ? "measured" : "", VrrVideoRefusedFps() > 0.0 ? "refused" : "",
        adapt, HDR10PlusInVideo() ? "hdr10plus" : "",
        m_stereo3dSignal.load(std::memory_order_relaxed),
        m_stereo3dBy.load(std::memory_order_relaxed),
        StringUtils::Format("{}x{}", cache.GetVideoWidth(), cache.GetVideoHeight()));
    const auto sound = ReadPlayingSound(*player);
    const auto& format = sound.sink;
    std::string sink = sound.missing ? "none" : "unknown";
    if (sound.ready)
      sink = StringUtils::Format("{} {} {} {}", static_cast<int>(format.m_dataFormat),
                                 format.m_channelLayout.Count(), format.m_sampleRate,
                                 static_cast<int>(format.m_streamInfo.m_type));
    facts.sound = SUM::Join(sink, std::to_string(sound.ticket), sound.track.codecName,
                            std::to_string(sound.track.channels), sound.channels,
                            sound.presentation.objects ? sound.presentation.bedName : "");
    // (the badges of its start: what goes out, as it is now)
    badges.picture = KODI::UTILS::START_BADGES::PictureOf(
        m_outputSent, value("hades.dv.state") == "native", value("hades.dv.layers"),
        value("hades.src.hdrtype"));
    if (sound.ready && !sound.track.codecName.empty())
      badges.sound = format.m_streamInfo.m_type != CAEStreamInfo::STREAM_TYPE_NULL
                         ? KODI::UTILS::START_BADGES::PassedThrough(
                               BitstreamName(format.m_streamInfo.m_type), sound.track.codecName)
                         : KODI::UTILS::START_BADGES::Decoded(
                               static_cast<int>(format.m_channelLayout.Count()));
  }
  const auto nowMs = static_cast<uint32_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count());
  SUM::Step step = m_playSummary.Update(nowMs, facts);
  CGUIDialogHadesBadges::Update(facts.playing ? std::optional(facts.video) : std::nullopt,
                                step.state == SUM::State::READY, badges);
  UpdateMiniInfo(facts.playing ? facts.video : 0, step.state == SUM::State::READY, badges, now);
  if (step.clear || (step.state == SUM::State::CHANGING && m_playStatePublished == "ready"))
    home->BeginPlayerInfo();
  if (step.state == SUM::State::READY && m_playStatePublished.empty())
    step.publish = true; // Restore the settled summary immediately after Home was cleared.
  // the values of a video that ended, or of the one before the video that began, go first
  if (step.clear)
    for (const std::string_view key : SUM::KEYS)
    {
      auto& published = m_playerInfoPublished[std::string(key)];
      if (!published.empty())
      {
        home->SetProperty(std::string(key), "");
        published.clear();
      }
    }
  // ... the values, once, from the code of the player information (the same values as its page)
  if (step.publish)
    PublishPlayerInfo(true);
  // ... and then the video and the state that say whose they are
  const std::string id = step.state == SUM::State::NONE ? "" : std::to_string(facts.video);
  if (id != m_playIdPublished)
  {
    home->SetProperty(SUM::ID_PROPERTY, id);
    m_playIdPublished = id;
  }
  const std::string state = SUM::StateName(step.state);
  if (state != m_playStatePublished)
  {
    home->SetProperty(SUM::STATE_PROPERTY, state);
    m_playStatePublished = state;
    if (step.state == SUM::State::READY)
    {
      const auto published = [this](const char* key) { return m_playerInfoPublished[key]; };
      CLog::Log(LOGINFO,
                "Playback summary of video {}: {}; the display is sent {} ({} bits); the sound "
                "{}, {} {}",
                id, published("hades.sum.vbadge"), published("hades.out.signal"),
                published("hades.out.depth"), published("hades.sum.abadge"),
                published("hades.audio.path"), published("hades.audio.format"));
    }
  }
}

void CWinSystemGbmGLESContext::WatchPlayback(const std::map<std::string, std::string>& info,
                                             std::chrono::steady_clock::time_point now)
{
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  KODI::UTILS::CPlaybackWatch::Facts facts;
  if (player && player->IsPlayingVideo())
  {
    facts.video = DVBRIDGE::VideoNumber();
    if (!m_outputSent.empty())
    {
      const std::string name = m_outputSent == "dolbyvision" ? "Dolby Vision"
                               : m_outputSent == "hdr10plus" ? "HDR10+"
                                                             : m_outputSent;
      facts.output = StringUtils::Format("{}  {}x{}  {:.3f} Hz",
                                         name == m_outputSent ? StringUtils::ToUpper(name) : name,
                                         m_nWidth, m_nHeight, m_fRefreshRate);
    }
    const auto layers = info.find("hades.dv.layers");
    facts.layerMissing = layers != info.end() && layers->second == "FELGAP";
    facts.seeks = m_dvStepSeeks.load(std::memory_order_relaxed);
  }
  KODI::UTILS::CPlaybackWatch::Get().Look(facts, now);

  const bool steady = facts.video != 0 && !player->IsPaused() && player->GetPlaySpeed() == 1.0f &&
                      !CServiceBroker::GetDataCacheCore().IsSeeking();

  // Hades: ... the frames that Kodi lost in steady playback, sustained (CLostFrames): not around a
  // start, a new mode, a seek, a chapter or a change of stream (the renderer's queue emptied), a pause
  // or another speed; what is lost while the player buffers is counted apart. Watched for as long as the
  // video plays, not from when the player information opens: who opens it because the picture stutters
  // is told so at once
  {
    const double t = std::chrono::duration<double>(now.time_since_epoch()).count();
    if (facts.video != m_lostFramesVideo)
    {
      m_lostFramesVideo = facts.video;
      m_lostFrames = {};
      m_lostFrames.Restart(t);
      // (and the offset of the picture to its sound is the new video's)
      VideoLagReport(true);
      m_avOffsetMs.reset();
    }
    if (facts.video != 0)
    {
      auto& cache = CServiceBroker::GetDataCacheCore();
      const unsigned int outputs = m_videoOutputs.load(std::memory_order_relaxed);
      if (outputs != m_lostFramesOutputs || facts.seeks != m_lostFramesSeeks || !steady)
      {
        m_lostFramesOutputs = outputs;
        m_lostFramesSeeks = facts.seeks;
        m_lostFrames.Restart(t);
      }
      m_lostFrames.Sample(t, cache.GetVideoDropped(), cache.GetVideoSkipped(), player->IsCaching());
    }
  }

  // Hades: ... and the light of the film as it plays, drawn while the player information is open: at once
  // when it opens, and then every few seconds (CL1Graph::ShowSeen())
  m_lightSeen.Look(facts.video, facts.seeks, facts.video ? player->GetTime() / 1000.0 : 0.0,
                   steady);
  if (!m_playerInfoPage)
    m_lightDrawn = {};
  else if (now - m_lightDrawn >= std::chrono::seconds(5) && m_lightSeen.TakeNew())
  {
    m_lightDrawn = now;
    KODI::DOVI::CL1Graph::ShowSeen(m_lightSeen.Series(), player->GetTotalTime() / 1000.0);
  }
}

void CWinSystemGbmGLESContext::UpdateMiniInfo(unsigned int video,
                                              bool ready,
                                              const KODI::UTILS::START_BADGES::Badges& badges,
                                              std::chrono::steady_clock::time_point now)
{
  // (nothing is worked out while the line is off, but for the look at its setting)
  KODI::UTILS::MINI_INFO::Parts parts;
  if (video != 0 && ready &&
      CGUIDialogHadesMiniInfo::Corner() != KODI::UTILS::MINI_INFO::Corner::OFF)
  {
    const auto words = [](const KODI::UTILS::START_BADGES::Badge& badge)
    { return badge.detail.empty() ? badge.name : badge.name + " " + badge.detail; };
    const auto& watch = KODI::UTILS::CPlaybackWatch::Get();
    parts.picture = words(badges.picture);
    // (the badges say SDR only of a video that is not)
    if (parts.picture.empty() && m_outputSent == "sdr")
      parts.picture = "SDR";
    parts.sound = words(badges.sound);
    parts.mbits = watch.Mbits();
    parts.lost =
        StringUtils::Format(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(66144),
                            watch.Ledger().Lost());
    MiniInfoArea();
  }
  CGUIDialogHadesMiniInfo::Update(std::chrono::duration<double>(now.time_since_epoch()).count(),
                                  video, parts);
}

void CWinSystemGbmGLESContext::MiniInfoArea()
{
  // The picture on the screen, and in it the active area that the RPU of the last picture gives:
  // over a bar, the line would take that bar into the area that the display is told.
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  CRect source, dest, view;
  if (!player || !player->GetRects(source, dest, view) || m_nWidth <= 0 || m_nHeight <= 0)
    return;
  float left = dest.x1, top = dest.y1, right = dest.x2, bottom = dest.y2;
  if (m_dvSignalling && m_dvBridge)
  {
    const auto& detail = m_dvBridge->GetPresentedDetail();
    auto& cache = CServiceBroker::GetDataCacheCore();
    const int width = cache.GetVideoWidth(), height = cache.GetVideoHeight();
    int area[4] = {};
    if (detail.valid && detail.l5[0] >= 0 && width > 0 && height > 0)
    {
      const unsigned int offsets[4] = {
          static_cast<unsigned int>(detail.l5[0]), static_cast<unsigned int>(detail.l5[1]),
          static_cast<unsigned int>(detail.l5[2]), static_cast<unsigned int>(detail.l5[3])};
      if (!dvbridge_l5_offsets_area(width, height, offsets,
                                    CDVBridgeGLES::L5OfPicture(DVBRIDGE::VideoNumber()), area))
      {
        const float x = dest.Width() / width, y = dest.Height() / height;
        right = left + area[2] * x;
        bottom = top + area[3] * y;
        left += area[0] * x;
        top += area[1] * y;
      }
    }
  }
  const float w = static_cast<float>(m_nWidth), h = static_cast<float>(m_nHeight);
  CGUIDialogHadesMiniInfo::Inset({left / w, top / h, 1.0f - right / w, 1.0f - bottom / h});
}

void CWinSystemGbmGLESContext::AnnouncePlaybackMode(const std::map<std::string, std::string>& info)
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const bool playing = player && player->IsPlayingVideo();
  // (the announcer is fed while the setting is off too, so that turning it on during a video does
  // not tell about a video that began long ago: it has decided by then)
  const bool on = BoolSetting(settings, CSettings::SETTING_VIDEOSCREEN_HADESPLAYBACKMODE, false);
  const auto value = [&info](const char* key)
  {
    const auto it = info.find(key);
    return it == info.end() ? std::string() : it->second;
  };
  KODI::UTILS::PlaybackModeInfo mode;
  mode.source = value("hades.src.hdrtype");
  mode.output = value("hades.out.hdrtype");
  mode.layers = value("hades.dv.layers");
  if (const auto* selected = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
      selected && selected->htotal && selected->vtotal)
    mode.mode = ShownModeTextOf(*selected, *this);
  // (how two formats are joined, in the language of the interface: "{0} to {1}")
  const std::string text = m_modeAnnouncer.Update(CTimeUtils::GetFrameTime(), playing,
                                                  m_playbackStarts.load(std::memory_order_relaxed),
                                                  mode, CGUIUtils::GetHadesString(62262, 54262));
  if (text.empty() || !on)
    return;
  CLog::Log(LOGINFO, "Playback mode: {}", text);
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info,
                                        CGUIUtils::GetHadesString(61103, 52504), text, 5000);
}

void CWinSystemGbmGLESContext::DVGpuTimerMark(bool begin)
{
  if (!m_dvGpuTimerChecked)
  {
    m_dvGpuTimerChecked = true;
    if (IsExtSupported("GL_EXT_disjoint_timer_query"))
    {
      m_glGenQueriesEXT = reinterpret_cast<PFNGLGENQUERIESEXTPROC>(eglGetProcAddress("glGenQueriesEXT"));
      m_glDeleteQueriesEXT =
          reinterpret_cast<PFNGLDELETEQUERIESEXTPROC>(eglGetProcAddress("glDeleteQueriesEXT"));
      m_glQueryCounterEXT =
          reinterpret_cast<PFNGLQUERYCOUNTEREXTPROC>(eglGetProcAddress("glQueryCounterEXT"));
      m_glGetQueryObjectuivEXT = reinterpret_cast<PFNGLGETQUERYOBJECTUIVEXTPROC>(
          eglGetProcAddress("glGetQueryObjectuivEXT"));
      m_glGetQueryObjectui64vEXT = reinterpret_cast<PFNGLGETQUERYOBJECTUI64VEXTPROC>(
          eglGetProcAddress("glGetQueryObjectui64vEXT"));
    }
    const bool available = m_glGenQueriesEXT && m_glDeleteQueriesEXT && m_glQueryCounterEXT &&
                           m_glGetQueryObjectuivEXT && m_glGetQueryObjectui64vEXT &&
                           GpuTimestampBits() > 0;
    if (available)
    {
      for (auto& timer : m_dvGpuTimers)
      {
        m_glGenQueriesEXT(1, &timer.begin);
        m_glGenQueriesEXT(1, &timer.end);
      }
      m_gpuDisjoint.Join(m_dvDisjoint);
      m_gpuDisjoint.Join(m_dvPassesDisjoint);
    }
    if (!m_dvGpuTimerLogged)
    {
      m_dvGpuTimerLogged = true;
      CLog::Log(LOGINFO, "DVBridge: GPU timing of Dolby Vision frames {}",
                available ? std::string("available") : "unavailable (" + GpuTimerAbsence() + ")");
    }
  }
  auto& timer = m_dvGpuTimers[m_dvGpuTimerIndex];
  if (!timer.begin || !timer.end)
    return;
  if (begin)
  {
    if (timer.pending)
      return; // its previous result is not back yet: skip this frame
    m_glQueryCounterEXT(timer.begin, GL_TIMESTAMP_EXT);
    timer.begun = true;
  }
  else if (timer.begun)
  {
    m_glQueryCounterEXT(timer.end, GL_TIMESTAMP_EXT);
    timer.begun = false;
    timer.pending = true;
    m_dvGpuTimerIndex = (m_dvGpuTimerIndex + 1) % m_dvGpuTimers.size();
  }
}

bool CWinSystemGbmGLESContext::DVStepTimes(uint64_t format) const
{
  // (Hades, 3.0: a film made smaller for the shape of the screen is timed also where the setting never lowers the fidelity:
  // it is not lowered, and the film goes back to its place)
  return m_dvStepForced < 0 && (m_dvStepAuto || CDVFrameLoad::IsSmaller(format));
}

int CWinSystemGbmGLESContext::DVStepLevel(bool layered, uint64_t format, unsigned int ladder)
{
  // To measure on a GPU what each level saves, the setting (videoscreen.hadesdvstepmode) or
  // advancedsettings.xml can set one for every frame: <video><dvstepdown>N</dvstepdown></video>, N
  // from 0 to 3, which comes first. Else Kodi lowers the fidelity of a format only where its frames
  // do not keep up (CDVStepDown), unless the setting keeps the faithful picture always. Both are
  // read when native output starts (DVEngineRead()).
  if (!m_dvStepRead)
  {
    m_dvStepRead = true;
    m_dvStepForced = m_dvEngine.stepForced;
    m_dvStepAuto = m_dvEngine.stepAutomatic;
    if (m_dvStepForced < 0)
      m_dvStepLogged = false;
    else if (!m_dvStepLogged)
    {
      m_dvStepLogged = true;
      CLog::Log(LOGINFO,
                "DVBridge: the fidelity step-down of native Dolby Vision frames is forced to "
                "level {} by {}: {}{}",
                m_dvStepForced,
                m_dvEngine.stepByAdvanced ? "advancedsettings.xml (dvstepdown)"
                                          : "the setting (videoscreen.hadesdvstepmode)",
                DVStepWhat(m_dvStepForced, m_dvBridge && m_dvBridge->CCMComposer()),
                m_dvStepForced > 0 ? " (a frame for which that level changes nothing is drawn at "
                                     "the highest level under it that changes it, or exactly: the "
                                     "same picture)"
                                   : "");
    }
    if (m_dvStepForced < 0 && !m_dvStepAuto && !m_dvStepOffLogged)
    {
      m_dvStepOffLogged = true;
      CLog::Log(LOGINFO, "DVBridge: the fidelity of native Dolby Vision frames is never lowered "
                         "(the setting says never): they are drawn at fidelity step-down level 0 "
                         "even where the graphics cannot keep up with them");
    }
    if (m_dvStepAuto)
      m_dvStepOffLogged = false;
  }
  // A level that is set is drawn as the levels of the frame take it: a level that changes nothing
  // for it draws the picture of the level of its ladder above it, and that is the level it is
  // drawn and told at (the same bytes)
  if (m_dvStepForced >= 0)
    return CDVStepDown::Effective(ladder, m_dvStepForced);
  CDVStepDown::Step step;
  if (DVStepTimes(format) && format != 0)
  {
    step = m_dvStep.Now()[layered].Draw(format, CNativeFit::Ladder(format, ladder));
    DVStepReport(step, layered, format);
  }
  // Hades (3.0): a film made smaller for the shape of the screen: the level below is the film in its place (CNativeFit)
  if (CDVFrameLoad::IsSmaller(format))
    return 0;
  return CDVStepDown::Chosen(m_dvStepForced, m_dvStepAuto, step.level);
}

CDVStepDown::Pace CWinSystemGbmGLESContext::DVStepPace() const
{
  // Frames presented a frame ahead; else, while that can still be had (it comes first: no format
  // goes down meanwhile), the way that waits for now; else the way that waits for good
  if (m_dvAheadShown)
    return CDVStepDown::Pace::AHEAD;
#if defined(EGL_ANDROID_native_fence_sync) && defined(EGL_KHR_fence_sync)
  if (m_eglFence && !(m_dvAheadModeRead && m_dvAheadMode == CDVAhead::Mode::NEVER) &&
      !m_dvAhead.Off())
    return CDVStepDown::Pace::PENDING;
#endif
  return CDVStepDown::Pace::WAITING;
}

void CWinSystemGbmGLESContext::DVStepPresented(const DVStepFrame& frame,
                                               bool late,
                                               CDVStepDown::Pace pace)
{
  if (frame.valid && frame.measured && DVStepTimes(frame.format))
    m_dvStep.Now()[frame.layered].Presented(frame.format, frame.level, late, pace,
                                            CNativeFit::Ladder(frame.format, frame.ladder));
  // Hades: ... and for the level of the conversion under the GUI, a frame with GUI elements
  if (frame.valid && frame.gui && m_dvStepForced < 0 && m_dvStepAuto)
    m_dvGuiLevel.Presented(frame.format, frame.base, frame.drawn, late, pace, DVRefreshPeriodMs());
  // Hades: ... and for the step-down level of the frames with GUI elements
  if (frame.valid && frame.guiStep && m_dvStepForced < 0 && m_dvStepAuto)
    m_dvGuiStep.Presented(frame.format, frame.base, frame.ladder, frame.level, late, pace,
                          DVRefreshPeriodMs());
}

void CWinSystemGbmGLESContext::DVGpuTimerPaced(CDVStepDown::Pace pace)
{
  if (m_dvGpuTimerFrame >= 0)
  {
    auto& timer = m_dvGpuTimers[static_cast<size_t>(m_dvGpuTimerFrame)];
    if (timer.pending)
    {
      timer.pace = pace;
      timer.paced = true;
    }
  }
  m_dvGpuTimerFrame = -1;
}

void CWinSystemGbmGLESContext::DVGuiLevelReport(const CDVGuiLevel::Step& step,
                                                uint64_t format,
                                                int level,
                                                bool converts)
{
  using Change = CDVGuiLevel::Change;
  if (step.change == Change::NONE)
    return;
  // which frames, and what the window that decided found
  const std::string which = StringUtils::Format(
      "{}/64 of the picture active, fidelity step-down level {}", CDVFrameLoad::Active64ths(format),
      level);
  const std::string window =
      step.pace == CDVStepDown::Pace::AHEAD
          ? StringUtils::Format("presented a frame ahead, {} of {} refreshes missed", step.lost,
                                step.presented)
          : StringUtils::Format("presented the way that waits, {} of {} frames over {:.1f} ms, {} "
                                "of {} refreshes missed",
                                step.over, step.frames, step.budgetMs, step.lost, step.presented);
  // the targets of the levels are freed when no format needs them
  const bool freed = (step.change == Change::DOWN || step.change == Change::NO_GAIN) &&
                     step.to == 0 && !m_dvGuiLevel.Above();
  if (freed && m_dvBridge)
    m_dvBridge->ReleaseGui();
  // Hades: a picture in YCbCr without an enhancement residual (HDR10 and HDR10+ sent as Dolby
  // Vision, profile 8, profile 7 without its layer drawn): its only level sends the frames with GUI
  // elements converted to BT.2020 instead of in the source transport (the frames without them stay
  // in the source transport)
  if (converts)
  {
    if (step.change == Change::NO_GAIN)
      CLog::Log(LOGINFO,
                "DVBridge: frames with GUI elements over a picture without an enhancement residual: "
                "sent converted they took {:.1f} ms of {:.1f} ms, not less than in the source "
                "transport ({:.1f} ms): it saves nothing, and they go out in the source transport "
                "again ({}; {})",
                step.averageMs, step.periodMs, step.estimateMs, which, window);
    else if (step.change == Change::UP)
      // (a warning: from here those frames are not the source transport's bytes)
      CLog::Log(LOGWARNING,
                "DVBridge: frames with GUI elements over a picture without an enhancement residual: "
                "{:.1f} ms of {:.1f} ms in the source transport, they go out converted to BT.2020 "
                "from now on (the luma the same but in a few pixels, the chroma rows between the "
                "sited ones interpolated by another filter); the frames without GUI elements are as "
                "before ({}; {})",
                step.averageMs, step.periodMs, which, window);
    else
      CLog::Log(LOGINFO,
                "DVBridge: frames with GUI elements over a picture without an enhancement residual: "
                "{:.1f} ms of {:.1f} ms in the source transport (by what they take converted now, "
                "{:.1f} ms), which fits with room to spare: they go out in the source transport "
                "again ({}; {})",
                step.estimateMs, step.periodMs, step.averageMs, which, window);
    return;
  }
  if (step.change == Change::NO_GAIN)
    CLog::Log(
        LOGINFO,
        "DVBridge: P5 frames with GUI elements: level {} took {:.1f} ms of {:.1f} ms, not "
        "less than level {} had taken ({:.1f} ms): it saves nothing, and the conversion under "
        "the GUI is at level {} again{} ({}; {})",
        step.from, step.averageMs, step.periodMs, step.to, step.estimateMs, step.to,
        freed ? ", and the targets of the conversion are freed" : "", which, window);
  else if (step.change == Change::UP && step.to == 1)
    CLog::Log(LOGINFO,
              "DVBridge: P5 frames with GUI elements: {:.1f} ms of {:.1f} ms, the conversion under "
              "the GUI takes the picture under each pixel from its own pass from now on (the same "
              "bytes, 132.7 MB more) ({}; {})",
              step.averageMs, step.periodMs, which, window);
  else if (step.change == Change::UP)
    // (a warning: from here the bytes under the GUI are not those of the exact conversion)
    CLog::Log(LOGWARNING,
              "DVBridge: P5 frames with GUI elements: {:.1f} ms of {:.1f} ms, the rounding of the "
              "conversion under the GUI is simplified (at most 1 code in near-ties) from now on; "
              "the frames without GUI elements and the pixels not drawn over are as before ({}; "
              "{})",
              step.averageMs, step.periodMs, which, window);
  else if (step.to == 1)
    CLog::Log(LOGINFO,
              "DVBridge: P5 frames with GUI elements: {:.1f} ms of {:.1f} ms with the exact "
              "rounding (by what the simplified one takes now, {:.1f} ms), which fits with room to "
              "spare: the rounding of the conversion under the GUI is exact again ({}; {})",
              step.estimateMs, step.periodMs, step.averageMs, which, window);
  else
    CLog::Log(LOGINFO,
              "DVBridge: P5 frames with GUI elements: {:.1f} ms of {:.1f} ms with the conversion "
              "under the GUI as it was (by what it takes from its own pass now, {:.1f} ms), which "
              "fits with room to spare: as it was again{} ({}; {})",
              step.estimateMs, step.periodMs, step.averageMs,
              freed ? ", and the targets of the conversion are freed" : "", which, window);
}

void CWinSystemGbmGLESContext::DVGuiStepReport(const CDVGuiStep::Step& step, uint64_t format)
{
  using Why = CDVGuiStep::Why;
  if (!step.changed && step.why != Why::NOTHING_KEEPS_UP)
    return;
  // which frames, and what the window that decided found
  const std::string which = StringUtils::Format(
      "{}/64 of the picture active{}, the frames without GUI elements at level {}",
      CDVFrameLoad::Active64ths(format),
      CDVFrameLoad::WithResidual(format) ? ", the residual of the enhancement layer drawn" : "",
      step.base);
  const std::string window =
      step.pace == CDVStepDown::Pace::AHEAD
          ? StringUtils::Format("{:.1f} ms on average against {:.1f} ms, presented a frame ahead, "
                                "{} of {} refreshes missed",
                                step.averageMs, step.budgetMs, step.lost, step.presented)
          : StringUtils::Format("presented the way that waits, {} of {} frames over {:.1f} ms "
                                "({:.1f} ms on average), {} of {} refreshes missed",
                                step.over, step.frames, step.budgetMs, step.averageMs, step.lost,
                                step.presented);
  std::string known = "what the levels took:";
  for (int level = step.base; level < CDVStepDown::LEVELS; ++level)
  {
    if (!CDVStepDown::In(step.ladder, level))
      continue;
    const double ms = step.knownMs[static_cast<size_t>(level)];
    known += ms > 0 ? StringUtils::Format(" {}: {:.1f} ms", level, ms)
                    : StringUtils::Format(" {}: not measured", level);
  }
  const bool ccm = m_dvBridge && m_dvBridge->CCMComposer();
  switch (step.why)
  {
    case Why::BEHIND:
      CLog::Log(LOGINFO,
                "DVBridge: frames with GUI elements over the picture do not keep up at fidelity "
                "step-down level {}: they are drawn at level {} ({}) while GUI elements are over "
                "the picture, from now on ({}; {}; {})",
                step.from, step.to, DVStepWhat(step.to, ccm), which, window, known);
      break;
    case Why::NO_GAIN:
      CLog::Log(LOGINFO,
                "DVBridge: frames with GUI elements over the picture do not keep up at any "
                "fidelity step-down level, and none below level {} is measured to save time: they "
                "are drawn at level {} ({}) from now on ({}; {}; {})",
                step.to, step.to, DVStepWhat(step.to, ccm), which, window, known);
      break;
    case Why::NOTHING_KEEPS_UP:
      CLog::Log(LOGINFO,
                "DVBridge: frames with GUI elements over the picture do not keep up at any "
                "fidelity step-down level: they stay at level {}, the fastest that was measured "
                "({}; {}; {})",
                step.to, which, window, known);
      break;
    case Why::FITS:
      CLog::Log(LOGINFO,
                "DVBridge: frames with GUI elements over the picture: level {} would take {:.1f} ms "
                "now, which fits the {:.1f} ms of a refresh with room to spare: they are drawn at "
                "level {} ({}) from now on, not {} ({}; {}; {})",
                step.to, step.estimateMs, step.periodMs, step.to, DVStepWhat(step.to, ccm),
                step.from, which, window, known);
      break;
    default:
      break;
  }
}

int CWinSystemGbmGLESContext::ConvStepLevel(uint64_t format, unsigned int ladder)
{
  // The settings of native output, read once a video (DVEngineRead(): videoscreen.hadesdvstepmode, and
  // advancedsettings.xml's <dvstepdown> before it)
  if (!m_convStepRead)
  {
    m_convStepRead = true;
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto settings = component ? component->GetSettings() : nullptr;
    const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
    CDVEngineSettings::Read read;
    read.step = settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVSTEPMODE)
                    ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVSTEPMODE)
                    : 0;
    CDVEngineSettings::Advanced fromFile;
    if (advanced)
      fromFile.stepDown = advanced->m_videoDVStepDown;
    const CDVEngineSettings engine = CDVEngineSettings::Resolve(read, fromFile);
    const bool changed =
        engine.stepForced != m_convStep.Forced() || engine.stepAutomatic != m_convStep.Automatic();
    m_convStep.Configure(engine.stepForced, engine.stepAutomatic);
    m_convStep.Restart();
    if (changed || !m_convStepTold)
    {
      m_convStepTold = true;
      if (engine.stepForced >= 0)
        CLog::Log(
            LOGINFO,
            "DVBridge: the fidelity step-down of Dolby Vision rebuilt for output as HDR10 or SDR "
            "is "
            "forced to level {} by {}: {} (a picture for which that level changes nothing is drawn "
            "at "
            "the highest level under it that changes it, or exactly)",
            engine.stepForced,
            engine.stepByAdvanced ? "advancedsettings.xml (dvstepdown)"
                                  : "the setting (videoscreen.hadesdvstepmode)",
            DVStepWhat(engine.stepForced, m_dvConvertBridge && m_dvConvertBridge->CCMComposer()));
      else if (!engine.stepAutomatic)
        CLog::Log(LOGINFO,
                  "DVBridge: the fidelity of Dolby Vision rebuilt for output as HDR10 or SDR is "
                  "never lowered (the setting says never): level 0 even where the graphics "
                  "cannot keep up");
      else
        CLog::Log(
            LOGINFO,
            "DVBridge: Dolby Vision rebuilt for output as HDR10 or SDR is drawn faithfully "
            "(fidelity "
            "step-down level 0) unless the graphics are measured not to keep up with its pictures, "
            "as native output (videoscreen.hadesdvstepmode: automatic); the enhancement layer is "
            "drawn at every level");
    }
  }
  // the pictures around a seek or a change of stream are left out (as for native output: m_dvStepSeeks)
  if (const unsigned int seeks = m_dvStepSeeks.load(std::memory_order_relaxed);
      seeks != m_convSeeksSeen)
  {
    m_convSeeksSeen = seeks;
    m_convStep.Restart();
  }
  CDVStepDown::Step step;
  const int level = m_convStep.Level(format, ladder, &step);
  ConvStepReport(step, format);
  return level;
}

void CWinSystemGbmGLESContext::ConvTimerMark(bool begin, const CDVConvertStep::Frame& frame)
{
  if (!m_convStep.Measuring())
    return;
  if (!m_convTimersMade)
  {
    m_convTimersMade = true;
    if (IsExtSupported("GL_EXT_disjoint_timer_query"))
    {
      if (!m_glGenQueriesEXT)
        m_glGenQueriesEXT =
            reinterpret_cast<PFNGLGENQUERIESEXTPROC>(eglGetProcAddress("glGenQueriesEXT"));
      if (!m_glDeleteQueriesEXT)
        m_glDeleteQueriesEXT =
            reinterpret_cast<PFNGLDELETEQUERIESEXTPROC>(eglGetProcAddress("glDeleteQueriesEXT"));
      if (!m_glQueryCounterEXT)
        m_glQueryCounterEXT =
            reinterpret_cast<PFNGLQUERYCOUNTEREXTPROC>(eglGetProcAddress("glQueryCounterEXT"));
      if (!m_glGetQueryObjectuivEXT)
        m_glGetQueryObjectuivEXT = reinterpret_cast<PFNGLGETQUERYOBJECTUIVEXTPROC>(
            eglGetProcAddress("glGetQueryObjectuivEXT"));
      if (!m_glGetQueryObjectui64vEXT)
        m_glGetQueryObjectui64vEXT = reinterpret_cast<PFNGLGETQUERYOBJECTUI64VEXTPROC>(
            eglGetProcAddress("glGetQueryObjectui64vEXT"));
    }
    if (m_glGenQueriesEXT && m_glDeleteQueriesEXT && m_glQueryCounterEXT &&
        m_glGetQueryObjectuivEXT && m_glGetQueryObjectui64vEXT && GpuTimestampBits() > 0)
    {
      for (auto& timer : m_convTimers)
      {
        m_glGenQueriesEXT(1, &timer.begin);
        m_glGenQueriesEXT(1, &timer.end);
      }
      m_gpuDisjoint.Join(m_convDisjoint);
    }
    else
      CLog::Log(LOGINFO,
                "DVBridge: the pictures of Dolby Vision rebuilt for output as HDR10 or SDR are not "
                "timed ({}): their fidelity is not lowered",
                GpuTimerAbsence());
  }
  auto& timer = m_convTimers[m_convTimerIndex];
  if (!timer.begin || !timer.end)
    return;
  if (begin)
  {
    if (timer.pending)
      return; // (its result is not back yet: this picture is not timed)
    m_glQueryCounterEXT(timer.begin, GL_TIMESTAMP_EXT);
    timer.begun = true;
  }
  else if (timer.begun)
  {
    timer.begun = false;
    // (nothing new was drawn: nothing to measure)
    if (!frame.valid)
      return;
    m_glQueryCounterEXT(timer.end, GL_TIMESTAMP_EXT);
    timer.pending = true;
    timer.frame = frame;
    m_convTimerIndex = (m_convTimerIndex + 1) % m_convTimers.size();
  }
}

void CWinSystemGbmGLESContext::ConvTimerCollect()
{
  if (!m_glGetQueryObjectuivEXT || !m_convTimers[0].begin)
    return;
  // (a disjoint period makes the results in flight useless: CGpuDisjoint)
  const bool disjoint = GpuDisjointLost(m_convDisjoint);
  const double periodMs = DVRefreshPeriodMs();
  // An unavailable result may arrive after the driver has cleared its
  // disjoint flag. Keep that information with each affected query.
  if (disjoint)
    for (auto& timer : m_convTimers)
      if (timer.pending)
        timer.invalid = true;
  for (size_t n = 0; n < m_convTimers.size(); ++n)
  {
    auto& timer = m_convTimers[(m_convTimerIndex + n) % m_convTimers.size()];
    if (!timer.pending)
      continue;
    GLuint available = 0;
    m_glGetQueryObjectuivEXT(timer.end, GL_QUERY_RESULT_AVAILABLE_EXT, &available);
    if (!available)
      break;
    timer.pending = false;
    if (timer.invalid)
    {
      timer.invalid = false;
      continue;
    }
    GLuint64 start = 0, finish = 0;
    m_glGetQueryObjectui64vEXT(timer.begin, GL_QUERY_RESULT_EXT, &start);
    m_glGetQueryObjectui64vEXT(timer.end, GL_QUERY_RESULT_EXT, &finish);
    if (finish <= start)
      continue;
    const double ms = static_cast<double>(finish - start) / 1e6;
    HADES_SCOPES::FrameTimed(ms, HADES_SCOPES::FilmFrame::DIRECT, false);
    // (Hades: a higher clock of the GPU first, where it may help: GPUPOWER::CClockRaise)
    const auto step = m_convStep.Timed(timer.frame, ms, periodMs, m_gpuPower && m_gpuPower->MayHelp());
    GpuPowerPace(step);
    ConvStepReport(step, timer.frame.format);
  }
}

void CWinSystemGbmGLESContext::ConvTimersFree()
{
  if (m_glDeleteQueriesEXT)
    for (auto& timer : m_convTimers)
      if (timer.begin)
      {
        m_glDeleteQueriesEXT(1, &timer.begin);
        m_glDeleteQueriesEXT(1, &timer.end);
      }
  HADES_SCOPES::FramesForgotten();
  m_convTimers = {};
  m_convTimerIndex = 0;
  m_convTimersMade = false;
}

void CWinSystemGbmGLESContext::ConvStepReport(const CDVStepDown::Step& step, uint64_t format)
{
  using Why = CDVStepDown::Why;
  if (!step.changed && step.why != Why::NOTHING_KEEPS_UP)
    return;
  const std::string which =
      StringUtils::Format("pictures {} the residual of an enhancement layer",
                          CDVFrameLoad::WithResidual(format) ? "with" : "without");
  const std::string window =
      StringUtils::Format("{} of {} pictures took more than the {:.1f} ms that a picture can take "
                          "of the {:.1f} ms of a refresh ({:.1f} "
                          "ms of GPU time on average); {} of {} refreshes missed",
                          step.over, step.frames, step.budgetMs, step.periodMs, step.averageMs,
                          step.lost, step.presented);
  std::string known = "what the levels took:";
  for (int level = 0; level < CDVStepDown::LEVELS; ++level)
  {
    if (!CDVStepDown::In(step.ladder, level))
      continue;
    const double ms = step.knownMs[static_cast<size_t>(level)];
    known += ms > 0 ? StringUtils::Format(" {}: {:.1f} ms", level, ms)
                    : StringUtils::Format(" {}: not measured", level);
  }
  const bool ccm = m_dvConvertBridge && m_dvConvertBridge->CCMComposer();
  switch (step.why)
  {
    case Why::BEHIND:
      CLog::Log(LOGINFO,
                "DVBridge: Dolby Vision rebuilt for output as HDR10 or SDR does not keep up at "
                "fidelity step-down "
                "level {}: drawn at level {} from now on ({}; the enhancement layer is still "
                "drawn) ({}; {}; {})",
                step.from, step.to, DVStepWhat(step.to, ccm), which, window, known);
      break;
    case Why::NO_GAIN:
      CLog::Log(LOGINFO,
                "DVBridge: Dolby Vision rebuilt for output as HDR10 or SDR does not keep up at any "
                "fidelity "
                "step-down level, and none below level {} is measured to save time: drawn at level "
                "{} ({}) from "
                "now on ({}; {}; {})",
                step.to, step.to, DVStepWhat(step.to, ccm), which, window, known);
      break;
    case Why::NOTHING_KEEPS_UP:
      CLog::Log(LOGINFO,
                "DVBridge: Dolby Vision rebuilt for output as HDR10 or SDR does not keep up at any "
                "fidelity "
                "step-down level: it stays at level {}, the fastest that was measured ({}; {}; {})",
                step.to, which, window, known);
      break;
    case Why::FITS:
      CLog::Log(LOGINFO,
                "DVBridge: Dolby Vision rebuilt for output as HDR10 or SDR: level {} would take "
                "{:.1f} ms now, "
                "which fits the {:.1f} ms of a refresh with room to spare: drawn at level {} ({}) "
                "from now on, "
                "not {} ({}; {}; {})",
                step.to, step.estimateMs, step.periodMs, step.to, DVStepWhat(step.to, ccm),
                step.from, which, window, known);
      break;
    case Why::LADDER:
      CLog::Log(LOGINFO,
                "DVBridge: Dolby Vision rebuilt for output as HDR10 or SDR: {} have other levels "
                "now; drawn at "
                "level {} ({}), the level found for them, not {}",
                which, step.to, DVStepWhat(step.to, ccm), step.from);
      break;
    default:
      break;
  }
}

void CWinSystemGbmGLESContext::DVStepReport(const CDVStepDown::Step& step,
                                            bool layered,
                                            uint64_t format)
{
  using Why = CDVStepDown::Why;
  if (!step.changed && step.why != Why::NOTHING_KEEPS_UP)
    return;
  // which frames: the kind of stream, how much of the picture is active, and whether the residual
  // of the enhancement layer is drawn
  const std::string which = StringUtils::Format(
      "{} an enhancement layer{}, {}/64 of the picture active", layered ? "with" : "without",
      CDVFrameLoad::WithResidual(format) ? " whose residual is drawn" : "",
      CDVFrameLoad::Active64ths(format));
  // what the window that decided found
  std::string window;
  if (step.pace == CDVStepDown::Pace::AHEAD)
    window = StringUtils::Format(
        "{:.1f} ms of GPU time on average over {} frames, against the {:.1f} ms that frames "
        "presented a frame ahead can take of the {:.1f} ms of a refresh; {} of {} refreshes "
        "missed",
        step.averageMs, step.frames, step.budgetMs, step.periodMs, step.lost, step.presented);
  else
    window = StringUtils::Format(
        "{} of {} frames took more than the {:.1f} ms that a frame presented the way that waits "
        "can take of the {:.1f} ms of a refresh ({:.1f} ms on average); {} of {} refreshes missed",
        step.over, step.frames, step.budgetMs, step.periodMs, step.averageMs, step.lost,
        step.presented);
  // what each level of the ladder took
  std::string known = "what the levels took:";
  for (int level = 0; level < CDVStepDown::LEVELS; ++level)
  {
    if (!CDVStepDown::In(step.ladder, level))
      continue;
    const double ms = step.knownMs[static_cast<size_t>(level)];
    known += ms > 0 ? StringUtils::Format(" {}: {:.1f} ms", level, ms)
                    : StringUtils::Format(" {}: not measured", level);
  }
  // Hades (3.0): the frames of a film made smaller for the shape of the screen: nothing is lowered for them, the film goes
  // back to its place, where it is what it was without that option
  if (CDVFrameLoad::IsSmaller(format))
  {
    if (!m_dvSmaller.Found(format, step.why))
      return;
    CLog::Log(LOGINFO,
              "DVBridge: the film made smaller for the shape of the screen, frames {}, does not keep up: it goes out where it "
              "comes until the video ends, and so do from their start the videos of this kind that come after it, until the "
              "setting is turned off and on ({})",
              which, window);
    if (step.changed)
      DVStepRemember();
    return;
  }
  if (step.why == Why::NOTHING_KEEPS_UP)
  {
    CLog::Log(LOGINFO,
              "DVBridge: frames {} do not keep up at any fidelity step-down level that changes "
              "anything for them: they stay at level {}, the fastest that was measured ({}; {})",
              which, step.to, window, known);
    return;
  }
  std::string why;
  switch (step.why)
  {
    case Why::BEHIND:
      why = "the frames do not keep up: " + window;
      break;
    case Why::NO_GAIN:
      why = "no level keeps up, and none below this one is measured to save time: " + window;
      break;
    case Why::FITS:
      why = StringUtils::Format("level {} would take {:.1f} ms now, which fits the {:.1f} ms of a "
                                "refresh with room to spare ({})",
                                step.to, step.estimateMs, step.periodMs, window);
      break;
    case Why::UNTRIED:
      why =
          StringUtils::Format("level {} was found with another driver or build and leaves room to "
                              "spare here, and level {} has not been measured with these ({})",
                              step.from, step.to, window);
      break;
    default:
      why = "the levels that change anything for these frames are others now (another "
            "transport or another renderer): they go on at what was found for those levels (the "
            "faithful picture where nothing was), and what was found for the others is kept for "
            "when they come back";
      break;
  }
  CLog::Log(LOGINFO,
            "DVBridge: frames {} are drawn at fidelity step-down level {} from now on ({}), not {}: "
            "{}; {}",
            which, step.to, DVStepWhat(step.to, m_dvBridge && m_dvBridge->CCMComposer()), step.from,
            why, known);
  // the frames of that load are other work for the choice of the way of drawing them
  m_dvPath.Now()[layered].Changed(format);
  DVStepRemember();
}

void CWinSystemGbmGLESContext::DVStepRemember()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  // (not what a copy found: DVLearnBegin())
  if (!m_dvPathNamed || !settings || m_dvStep.OnCopy() ||
      !settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVSTEP))
    return;
  const std::string before = settings->GetString(CSettings::SETTING_VIDEOSCREEN_HADESDVSTEP);
  const std::string after = CDVPathMemory::Put(
      before, m_dvPathKey, m_dvPathGpu, m_dvStep.Kept()[0].Known(), m_dvStep.Kept()[1].Known());
  // written with the other settings when Kodi stops
  if (after != before)
    settings->SetString(CSettings::SETTING_VIDEOSCREEN_HADESDVSTEP, after);
}

double CWinSystemGbmGLESContext::DVRefreshPeriodMs() const
{
  // one refresh period in ms: pixels per frame / pixel clock in kHz
  const auto* mode = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
  return mode && mode->clock ? static_cast<double>(mode->htotal) * mode->vtotal /
                                   static_cast<double>(mode->clock)
                             : 0.0;
}

void CWinSystemGbmGLESContext::DVFilmFrame(bool plays, bool alone)
{
  using HADES_SCOPES::FilmFrame;
  m_dvFilmFrame.reset();
  if (plays && m_dvBridge)
    m_dvFilmFrame = m_dvBridge->Direct() ? FilmFrame::DIRECT
                    : alone              ? FilmFrame::PICTURE
                                         : FilmFrame::COVERED;
}

void CWinSystemGbmGLESContext::DVGpuTimerTag(bool measured,
                                             bool path,
                                             bool asked,
                                             bool direct,
                                             bool layered,
                                             uint64_t load,
                                             bool playing,
                                             bool comparing,
                                             unsigned int ladder,
                                             bool gui,
                                             int top,
                                             bool converts,
                                             bool guiFree,
                                             bool guiStep,
                                             bool upscaled)
{
  auto& timer = m_dvGpuTimers[m_dvGpuTimerIndex];
  if (timer.begun)
  {
    timer.gui = gui;
    timer.base = m_dvStepBase;
    timer.guiStep = guiStep;
    timer.upscaled = upscaled;
    timer.film = m_dvFilmFrame;
    timer.top = top;
    timer.converts = converts;
    timer.drawn = 0; // (told once it is packed)
    timer.paced = false; // (... and once it is presented)
    timer.guiFree = guiFree;
    timer.ladder = ladder;
    timer.playing = playing;
    timer.measured = measured;
    timer.path = measured && path;
    timer.asked = measured && asked;
    timer.direct = measured && direct;
    timer.comparing = measured && comparing;
    timer.layered = layered;
    timer.load = load;
    timer.step = m_dvStepLevel;
  }
  else if (timer.begin)
  {
    // This frame is not timed: the result of the frame that had this timer before is not back.
    DVPathUntimed(measured && path, layered, load);
  }
}

void CWinSystemGbmGLESContext::DVPathUntimed(bool measured, bool layered, uint64_t load)
{
  // As with a frame that is timed: what is being measured of the other kind of stream waits,
  // and so does that of this kind when the frame is not one that is measured.
  m_dvPath.Now()[!layered].Interrupted();
  if (!measured)
    m_dvPath.Now()[layered].Interrupted();
  else
    DVPathReport(m_dvPath.Now()[layered].Untimed(load), layered, load, DVRefreshPeriodMs());
}

void CWinSystemGbmGLESContext::DVPathReport(const CDVPathChoice::Verdict& verdict,
                                            bool layered,
                                            uint64_t load,
                                            double periodMs)
{
  // which frames it is about: the kind of stream, and how much of the picture is active
  const char* kind = layered ? "with" : "without";
  const unsigned int active = CDVFrameLoad::Active64ths(load);
  if (verdict.givenUp)
    CLog::Log(LOGINFO,
              "DVBridge: the two ways of drawing a frame without GUI elements ({} an enhancement "
              "layer, {}/64 of the picture active) could not be compared (the picture or the GUI "
              "changed too often, the GPU gave no times, or the enhancement pictures could not be "
              "used): {} for now, compared again later",
              kind, active, verdict.direct ? "drawn directly" : "composed");
  if (!verdict.decided)
    return;
  if (verdict.undelivered)
    CLog::Log(LOGINFO,
              "DVBridge: a frame without GUI elements ({} an enhancement layer) cannot be drawn "
              "directly in this video: not tried again before the next one",
              kind);
  else
    CLog::Log(LOGINFO,
              "DVBridge: a frame without GUI elements ({} an enhancement layer, {}/64 of the "
              "picture active) takes {:.1f} ms of GPU time drawn directly and {:.1f} ms composed "
              "(fidelity step-down level {}), of the {:.1f} ms of a refresh: {} from now on{}",
              kind, active, verdict.directMs, verdict.composedMs, m_dvStepLevel, periodMs,
              verdict.direct ? "drawn directly" : "composed",
              verdict.shared      ? ", and so are the picture shapes that have not been compared"
              : verdict.confirmed ? ""
                                  : " (to be looked at again)");
  // every comparison that ends: one that a confirmed way lost takes it out of what is kept
  if (!verdict.undelivered)
    DVPathRemember();
}

void CWinSystemGbmGLESContext::DVPathRecall()
{
  if (m_dvPathRecalled)
    return;
  m_dvPathRecalled = true;
  // What tells the GPU and its driver (the GL strings: with Mesa they carry its version and
  // the kernel's) and the build: the time of either way can change with any of them.
  const auto text = [](GLenum name) {
    const GLubyte* value = glGetString(name);
    return std::string(value ? reinterpret_cast<const char*>(value) : "");
  };
  // ... and what advancedsettings.xml can turn off or force to measure it (video/dvearlymask,
  // video/dvstepdown), or change (video/dvccmcomposer: the composer, whose work is not the same).
  const std::string renderer = text(GL_RENDERER);
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (renderer.empty() || !settings ||
      !settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVPATH))
    return; // nothing to tell this GPU from another by, or no place to keep it: as before
  const auto advanced = component->GetAdvancedSettings();
  const std::string work =
      std::string(advanced && !advanced->m_videoDVEarlyMask ? "\nno early mask" : "") +
      (advanced && advanced->m_videoDVStepDown > 0
           ? "\nstep-down " + std::to_string(advanced->m_videoDVStepDown)
           : std::string()) +
      (advanced && !advanced->m_videoDVCCMComposer ? "\nlibplacebo composer" : "");
  m_dvPathKey = DVPathKey(renderer + '\n' + text(GL_VERSION) + '\n' +
                          CSysInfo::GetOsPrettyNameWithVersion() + work);
  // ... and the GPU alone, with the same work: after an update of the build or of the driver, what the last one found
  // with it is where this one starts (else the first Dolby Vision video after an update would be measured from the
  // defaults, which on an integrated AMD GPU with a FEL stream made it stutter until the ways were compared)
  m_dvPathGpu = DVPathKey("gpu\n" + DVPathGpu(renderer) + work);
  m_dvPathNamed = true;
  // ... and the fidelity step-down levels found for the picture formats (CDVStepDown), kept the
  // same way in a setting of their own
  // (what this GPU, driver and build found; else what the last driver or build found with this GPU: the place to
  // start from, measured again as anything found is, CDVPathMemory::Prior())
  bool elsewhere = false; // (the last one that was read: another driver or build found it)
  const auto recall = [this, &elsewhere](const std::string& all, std::array<std::string, 2>& texts)
  {
    elsewhere = !CDVPathMemory::Get(all, m_dvPathKey, texts[0], texts[1]);
    if (!elsewhere)
      return "an earlier session found with this GPU, driver and build";
    if (CDVPathMemory::Prior(all, m_dvPathGpu, texts[0], texts[1]))
      return "the last session of another driver or build found with this GPU";
    return static_cast<const char*>(nullptr);
  };
  std::array<std::string, 2> steps;
  const char* stepsFrom =
      settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVSTEP)
          ? recall(settings->GetString(CSettings::SETTING_VIDEOSCREEN_HADESDVSTEP), steps)
          : nullptr;
  if (stepsFrom)
  {
    for (size_t layered = 0; layered < steps.size(); ++layered)
    {
      // (of another driver or build the levels, and not what they took there)
      if (m_dvStep.Kept()[layered].Recall(steps[layered], elsewhere))
        CLog::Log(LOGINFO,
                  "DVBridge: frames {} an enhancement layer start at the fidelity step-down levels "
                  "that {} for their formats ({})",
                  layered ? "with" : "without", stepsFrom, steps[layered]);
    }
  }
  std::array<std::string, 2> known;
  const char* knownFrom =
      recall(settings->GetString(CSettings::SETTING_VIDEOSCREEN_HADESDVPATH), known);
  if (!knownFrom)
    return;
  for (size_t layered = 0; layered < known.size(); ++layered)
  {
    if (m_dvPath.Kept()[layered].Recall(known[layered]))
      CLog::Log(LOGINFO,
                "DVBridge: frames without GUI elements ({} an enhancement layer) are {} unless "
                "their picture shape found otherwise, as {} ({})",
                layered ? "with" : "without",
                m_dvPath.Kept()[layered].Direct() ? "drawn directly" : "composed", knownFrom,
                known[layered]);
  }
}

void CWinSystemGbmGLESContext::DVPathRemember()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  // (not what a copy found: DVLearnBegin())
  if (!m_dvPathNamed || !settings || m_dvPath.OnCopy() ||
      !settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVPATH))
    return;
  const std::string before = settings->GetString(CSettings::SETTING_VIDEOSCREEN_HADESDVPATH);
  const std::string after = CDVPathMemory::Put(
      before, m_dvPathKey, m_dvPathGpu, m_dvPath.Kept()[0].Known(), m_dvPath.Kept()[1].Known());
  // written with the other settings when Kodi stops
  if (after != before)
    settings->SetString(CSettings::SETTING_VIDEOSCREEN_HADESDVPATH, after);
}

void CWinSystemGbmGLESContext::DVGpuTimerCollect()
{
  if (!m_glGetQueryObjectuivEXT || !m_dvGpuTimers[0].begin)
    return;
  // a disjoint period invalidates pending results (CGpuDisjoint: read once a frame, told to every reader)
  const bool disjoint = GpuDisjointLost(m_dvDisjoint);
  // Hades: ... and so are those of the passes (libplacebo leaves this state to Kodi: libplacebo-9944), whose reader is
  // their own
  if (GpuDisjointLost(m_dvPassesDisjoint) && m_dvBridge)
    m_dvBridge->PassTimesLost();
  // In the order of the frames: the timer that the next frame takes is that of the oldest one.
  // An unavailable result may arrive after the driver has cleared its
  // disjoint flag. Keep that information with each affected query.
  if (disjoint)
    for (auto& timer : m_dvGpuTimers)
      if (timer.pending)
        timer.invalid = true;
  for (size_t n = 0; n < m_dvGpuTimers.size(); ++n)
  {
    auto& timer = m_dvGpuTimers[(m_dvGpuTimerIndex + n) % m_dvGpuTimers.size()];
    if (!timer.pending)
      continue;
    GLuint available = 0;
    m_glGetQueryObjectuivEXT(timer.end, GL_QUERY_RESULT_AVAILABLE_EXT, &available);
    if (!available)
      break; // ... and the ones after it are of later frames
    timer.pending = false;
    if (timer.invalid)
    {
      timer.invalid = false;
      DVPathUntimed(timer.path, timer.layered, timer.load);
      continue;
    }
    GLuint64 start = 0;
    GLuint64 finish = 0;
    m_glGetQueryObjectui64vEXT(timer.begin, GL_QUERY_RESULT_EXT, &start);
    m_glGetQueryObjectui64vEXT(timer.end, GL_QUERY_RESULT_EXT, &finish);
    if (finish <= start)
    {
      DVPathUntimed(timer.path, timer.layered, timer.load);
      continue;
    }
    const double ms = static_cast<double>(finish - start) / 1e6;
    m_dvStats.gpuFrames++;
    m_dvStats.gpuSumMs += ms;
    m_dvStats.gpuMaxMs = std::max(m_dvStats.gpuMaxMs, ms);
    m_dvStats.stepLow =
        m_dvStats.stepLow < 0 ? timer.step : std::min(m_dvStats.stepLow, timer.step);
    m_dvStats.stepHigh = std::max(m_dvStats.stepHigh, timer.step);
    // Hades (3.0): what the film leaves for whoever looks at it from a phone
    if (timer.film)
      HADES_SCOPES::FrameTimed(ms, *timer.film, m_dvAheadShown);
    // Whether frames call for being presented a frame ahead goes by all of them, with GUI
    // elements or without, while the video plays.
    if (timer.playing)
    {
      const double period = DVRefreshPeriodMs();
      // Hades: the seconds around a seek, and the first one after GUI elements come or go, decide
      // only for frames that cannot keep up at all (CDVAhead::Seeked(), Changed()). (Seeks before
      // the first frame of this output timed are those of its start: not set aside.)
      const unsigned int seeks = m_dvStepSeeks.load(std::memory_order_relaxed);
      const int gui = timer.measured ? 0 : 1;
      if (m_dvAheadGui >= 0)
      {
        if (seeks != m_dvAheadSeeksSeen)
          m_dvAhead.Seeked();
        if (gui != m_dvAheadGui)
          m_dvAhead.Changed();
      }
      m_dvAheadSeeksSeen = seeks;
      m_dvAheadGui = gui;
      // Hades: HDR over the tunnel: does it keep up (CHdr10TunnelGuard)
      if (m_outputHandover.HeldHdr10Tunnel())
        Hdr10TunnelGuardFrame(ms, false);
      // Hades: ... and the GPU time of the frames without GUI elements, for the misses that a GPU at
      // the edge of its time makes all along (CDVAhead::SustainedRuns())
      if (!gui)
        m_dvAhead.TimedWithoutGui(ms, period);
      const auto change = m_dvAhead.Measured(ms, period);
      if (change != CDVAhead::Change::NONE && m_dvAheadModeRead &&
          m_dvAheadMode == CDVAhead::Mode::NEEDED)
        CLog::Log(LOGINFO,
                  "DVBridge: the frames take {:.1f} ms of GPU time on average (fidelity step-down "
                  "level {}), of the {:.1f} ms of a refresh: presenting them a frame ahead is {} "
                  "called for",
                  m_dvAhead.Average(), timer.step, period,
                  change == CDVAhead::Change::NEEDED ? "now" : "no longer");
    }
    // Hades (V11): a frame drawn with the upscaler: its GPU time is the upscaler's (UpscaleStatsLog()); for the
    // step-down and the levels under the GUI it is no measure (DVGpuTimerTag(): not measured, below)
    if (timer.upscaled)
    {
      UpscaleTimed(ms, DVRefreshPeriodMs());
    }
    // Hades: the level of the conversion under the GUI (CDVGuiLevel), where Kodi chooses the
    // fidelity: the frames with GUI elements whose picture the bridge can draw above level 0 are
    // measured, at the pace they were presented at, and one without GUI elements while the video
    // plays leaves out the first ones that come after it
    if (m_dvStepForced < 0 && m_dvStepAuto)
    {
      // (Hades: a higher clock of the GPU first, where it may help: GPUPOWER::CClockRaise)
      const bool hold = m_gpuPower && m_gpuPower->MayHelp();
      if (timer.gui)
      {
        const auto step = m_dvGuiLevel.Measured(timer.load, timer.base, timer.drawn, timer.top, ms,
                                                DVRefreshPeriodMs(),
                                                timer.paced ? timer.pace : DVStepPace(), hold);
        GpuPowerGuiPace(GPUPOWER::PaceReport::From::GUI_LEVEL, step);
        DVGuiLevelReport(step, timer.load, timer.base, timer.converts);
      }
      else if (timer.guiFree)
        m_dvGuiLevel.Plain();
      // Hades: ... and the step-down level of the frames with GUI elements (CDVGuiStep), of the
      // same frames presented the same ways
      if (timer.guiStep)
      {
        const auto step = m_dvGuiStep.Measured(timer.load, timer.base, timer.ladder, timer.step, ms,
                                               DVRefreshPeriodMs(),
                                               timer.paced ? timer.pace : DVStepPace(), hold);
        GpuPowerGuiPace(GPUPOWER::PaceReport::From::GUI, step);
        DVGuiStepReport(step, timer.load);
      }
      else if (timer.guiFree)
        m_dvGuiStep.Plain();
    }
    // what is being measured of the other kind of stream waits meanwhile
    m_dvPath.Now()[!timer.layered].Interrupted();
    m_dvStep.Now()[!timer.layered].Interrupted();
    if (!timer.measured)
    {
      // A frame with GUI elements is always composed, and its time is that of the GUI too; one
      // of a picture that stands still was drawn with nothing being decoded.
      m_dvPath.Now()[timer.layered].Interrupted();
      m_dvStep.Now()[timer.layered].Interrupted();
      continue;
    }
    if (timer.direct)
    {
      m_dvStats.gpuDirectFrames++;
      m_dvStats.gpuDirectSumMs += ms;
    }
    else
    {
      m_dvStats.gpuComposedFrames++;
      m_dvStats.gpuComposedSumMs += ms;
    }
    const double periodMs = DVRefreshPeriodMs();
    // (whether the two ways of drawing its load were being compared when it was drawn, or are:
    // asked before its time is taken, which can begin or end a comparison)
    const bool comparing =
        timer.path && (timer.comparing || m_dvPath.Now()[timer.layered].Comparing(timer.load));
    // Hades: a frame that goes out in the source transport is not drawn one of the two
    // ways that the choice compares: what it measures waits
    if (timer.path)
      DVPathReport(
          m_dvPath.Now()[timer.layered].Measured(timer.asked, timer.direct, ms, periodMs, timer.load),
          timer.layered, timer.load, periodMs);
    else
      m_dvPath.Now()[timer.layered].Interrupted();
    // Hades: the fidelity step-down level of its format, where Kodi chooses it
    if (DVStepTimes(timer.load))
    {
      // (Hades: a higher clock of the GPU first, where it may help: GPUPOWER::CClockRaise)
      const auto step = m_dvStep.Now()[timer.layered].Measured(
          timer.load, timer.step, ms, periodMs, DVStepPace(), comparing, timer.direct,
          CNativeFit::Ladder(timer.load, timer.ladder),
          m_gpuPower && m_gpuPower->MayHelp());
      GpuPowerPace(step);
      DVStepReport(step, timer.layered, timer.load);
    }
  }
}

void CWinSystemGbmGLESContext::DVGpuTimerReset()
{
  if (m_glDeleteQueriesEXT)
    for (auto& timer : m_dvGpuTimers)
      if (timer.begin)
      {
        m_glDeleteQueriesEXT(1, &timer.begin);
        m_glDeleteQueriesEXT(1, &timer.end);
      }
  HADES_SCOPES::FramesForgotten();
  m_dvGpuTimers = {};
  m_dvGpuTimerIndex = 0;
  m_dvGpuTimerChecked = false; // queries are created again at the next DV frame
  // Hades: what a copy found in this output is dropped, and the way of drawing is measured again
  // in the next one unless its settings set it (DVLearnBegin())
  m_dvPath.End();
  m_dvStep.End();
  m_dvLearnBegun = false;
  for (auto& path : m_dvPath.Kept())
  {
    path.Restart();
    path.SetMode(CDVPathChoice::Mode::AUTOMATIC);
  }
  for (auto& step : m_dvStep.Kept())
    step.Restart();
  m_dvGuiLevel.Restart();
  m_dvGuiStep.Restart();
  m_dvGuiDrawn = 0;
  m_dvGpuTimerFrame = -1;
  for (auto& load : m_dvPathLoad)
    load.Reset();
  m_dvResidualLost = false;
  m_dvStill.Reset();
}

bool CWinSystemGbmGLESContext::DVAheadWanted()
{
#if defined(EGL_ANDROID_native_fence_sync) && defined(EGL_KHR_fence_sync)
  // Between transport frames only: the first one sets the output up, in a commit that waits.
  // And not while the output is meant to be off: the kernel refuses a commit that asks to be
  // told of its flip on an output that is off and stays off.
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!m_eglFence || !drm || !drm->IsActive() || !m_outputHandover.TransportOn())
    return false;
  // (as the settings were read when native output started: videoscreen.hadesdvaheadmode, and
  // <dvaheadalways>, which makes "when needed" "always")
  if (!m_dvAheadModeRead)
  {
    m_dvAheadModeRead = true;
    m_dvAheadMode = m_dvEngine.ahead == CDVEngineSettings::Ahead::NEVER    ? CDVAhead::Mode::NEVER
                    : m_dvEngine.ahead == CDVEngineSettings::Ahead::ALWAYS ? CDVAhead::Mode::ALWAYS
                                                                           : CDVAhead::Mode::NEEDED;
    // Hades: on nvidia-drm, frames ahead only where frames presented the way that waits miss their
    // refreshes again and again, measured, and not because of their GPU time
    // (CDVAhead::SetMissesOnly()): the way that waits is the one tried on NVIDIA
    const bool missesOnly =
        m_dvAheadMode == CDVAhead::Mode::NEEDED && DriverName() == "nvidia-drm";
    m_dvAhead.SetMissesOnly(missesOnly);
    if (missesOnly && !std::exchange(m_dvAheadMissesTold, true))
      CLog::Log(LOGINFO,
                "DVBridge: on nvidia-drm, Dolby Vision is presented a frame ahead only where "
                "frames presented the way that waits miss their refreshes again and again (as "
                "measured), not because of the time that the GPU takes for them: the way that "
                "waits is the one tried on NVIDIA (advancedsettings.xml: dvaheadalways asks for "
                "frames ahead always)");
  }
  return m_dvAhead.Wanted(m_dvAheadMode, DVRefreshPeriodMs());
#else
  return false;
#endif
}

bool CWinSystemGbmGLESContext::DVAheadFence()
{
#if defined(EGL_ANDROID_native_fence_sync) && defined(EGL_KHR_fence_sync)
  // A fence has its file once the commands before it are flushed.
  m_eglFence->CreateGPUFence();
  glFlush();
  const int fence = m_eglFence->FlushFence();
  if (fence >= 0)
  {
    m_DRM->SetInFenceFd(fence);
    return true;
  }
  DVAheadFailed("the GPU gave no fence for it");
#endif
  return false;
}

void CWinSystemGbmGLESContext::DVAheadFlipped(int64_t ns)
{
  // Hades: that frame was the first after a seek: the time since the flip before it is the seek's
  const bool afterSeek = std::exchange(m_dvAheadFlipSeek, false);
  // Hades: that frame reached the display in time (CDVPresentStall)
  m_dvPresentStall.Flipped();
  // Hades: ... and when, against the player's clock (CPresentLag)
  if (m_dvLagAheadNs > 0 && ns > 0)
  {
    m_dvLag.Add(CPresentLag::Way::AHEAD, m_dvLagAheadNs, ns);
    m_dvAv.Add(CPresentLag::Way::AHEAD, m_dvAvAheadNs, ns, ChosenAvSettings());
    MeasuredAdd(CMeasuredLatency::Way::AHEAD, m_dvModelAheadNs, ns);
  }
  m_dvLagAheadNs = m_dvAvAheadNs = m_dvModelAheadNs = 0;
  // The time between the flips of two frames in a row, as the kernel tells them: what says
  // whether a refresh was missed while frames are presented a frame ahead, where the time that
  // a presentation takes says little.
  if (ns > 0 && m_dvAheadLastFlipNs > 0 && ns > m_dvAheadLastFlipNs)
  {
    // Hades: the refreshes in between that kept a picture on the screen in place of a frame (see
    // KeepDVBridgeFrame()) were meant to be there: what is late is what comes after them
    const double periodMs = DVRefreshPeriodMs();
    const double gapMs = static_cast<double>(ns - m_dvAheadLastFlipNs) / 1e6 -
                         (periodMs > 0 ? m_dvAheadRepeats * periodMs : 0.0);
    if (!afterSeek)
    {
      m_dvStats.flips++;
      m_dvStats.flipGapMaxMs = std::max(m_dvStats.flipGapMaxMs, gapMs);
    }
    const bool late = periodMs > 0 && gapMs > 1.5 * periodMs;
    if (late && !afterSeek)
      m_dvStats.flipsLate++;
    // Hades: the frame of that flip came with its refresh, or not (the fidelity step-down)
    if (periodMs > 0)
      DVStepPresented(m_dvStepFlipFrame, late, CDVStepDown::Pace::AHEAD);
  }
  m_dvStepFlipFrame = {};
  m_dvAheadLastFlipNs = ns;
  m_dvAheadRepeats = 0;
}

void CWinSystemGbmGLESContext::DVAheadEnd(bool presented, const DVFlip& flip)
{
  // A commit that is refused without its fences too says nothing of them: the output does
  // not take the frame at all (see DVBridgeFrameShown()).
  if (flip.refused && presented)
    DVAheadFailed("the commit was refused with the fence of the frame");
  // (the times between flips are those of frames presented a frame ahead one after the other)
  if (!presented || !flip.ahead)
    DVAheadForgetFlip();
  if (!presented)
    return;
  bool ahead = flip.ahead;
  m_dvAheadPending = ahead;
  m_dvAheadLost = false;
  if (ahead)
  {
    m_dvAhead.Presented();
    m_dvStats.ahead++;
    // The next frame is drawn while the buffer of this one and the one on the screen are kept:
    // that takes a third one. Without it, the flip of this frame is waited for after all.
    auto& surface = m_GBM->GetDevice().GetSurface();
    if (!surface.HasFreeBuffers())
    {
      if (const int flipNow = m_DRM->TakeOutFenceFd();
          flipNow >= 0 && WaitFence(flipNow, DV_FLIP_WAIT_MS))
      {
        surface.ReleaseRetiredBuffer();
        m_dvAheadPending = false;
        m_dvPresentStall.Flipped(); // (Hades: it came in time)
      }
      ahead = false;
      // (Hades: and how many the window lets Kodi hold, as the ordinary output saw: TellWindowBuffers())
      const size_t held = surface.MostHeld();
      const std::string why = StringUtils::Format(
          "the output has no third buffer: the GBM implementation has none left to draw the next "
          "frame into while the one on the screen and the one queued for its flip are kept; the "
          "window lets Kodi hold {} of its buffers at once",
          held > 0 ? std::to_string(held) : std::string("2"));
      DVAheadFailed(why.c_str(), true);
    }
  }
  if (ahead != m_dvAheadShown)
  {
    m_dvAheadShown = ahead;
    // (Hades: one period later than Kodi's latency says the way that waits, as the ordinary output
    // a frame ahead: DVFrameLatencyAdjustmentMs())
    m_dvAheadLatencyMs =
        static_cast<float>(DVFrameLatencyAdjustmentMs(true, ahead, DVRefreshPeriodMs()));
    CLog::Log(LOGINFO, "DVBridge: frames are {} presented a frame ahead",
              ahead ? "now" : "no longer");
  }
}

void CWinSystemGbmGLESContext::DVAheadFailed(const char* what, bool forGood)
{
  const bool last = m_dvAhead.Failed(forGood);
  CLog::Log(LOGWARNING,
            "DVBridge: a frame could not be presented a frame ahead ({}); it is presented the way "
            "that waits{}",
            what,
            !last     ? ""
            : forGood ? ", and so are all frames until Kodi is started again"
                      : ", and so are the frames after it in this video");
}

CMeasuredLatency::Way CWinSystemGbmGLESContext::MeasuredWay() const
{
  // (as GetFrameLatencyAdjustment(): set when native output starts, and when its way changes)
  if (!m_dvSignalling)
    return CMeasuredLatency::Way::ORDINARY;
  return m_dvAheadShown ? CMeasuredLatency::Way::AHEAD : CMeasuredLatency::Way::WAITING;
}

std::string CWinSystemGbmGLESContext::MeasuredName(CMeasuredLatency::Way way)
{
  if (!m_latencyKeyRead)
  {
    m_latencyKeyRead = true;
    // What tells the GPU and its driver (the GL strings: with Mesa they carry its version and the
    // kernel's) and the build, as for the way of drawing a Dolby Vision frame (DVPathRecall()):
    // what a new driver does is measured again.
    const auto text = [](GLenum name)
    {
      const GLubyte* value = glGetString(name);
      return std::string(value ? reinterpret_cast<const char*>(value) : "");
    };
    const std::string renderer = text(GL_RENDERER);
    if (!renderer.empty())
      m_latencyKey = DVPathKey(renderer + '\n' + text(GL_VERSION) + '\n' +
                               CSysInfo::GetOsPrettyNameWithVersion());
  }
  const auto* mode = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
  if (!m_latencyKey || !mode || !mode->clock || !mode->htotal || !mode->vtotal)
    return {};
  auto& c = m_latencyCache;
  if (c.way != static_cast<int>(way) || c.clock != mode->clock || c.htotal != mode->htotal ||
      c.vtotal != mode->vtotal || c.hdisplay != mode->hdisplay || c.vdisplay != mode->vdisplay ||
      c.flags != mode->flags)
  {
    c = {mode->clock,    mode->htotal, mode->vtotal,          mode->hdisplay,
         mode->vdisplay, mode->flags,  static_cast<int>(way), {}};
    const auto milliHz = static_cast<unsigned int>(
        std::llround(static_cast<double>(mode->clock) * 1e6 /
                     (static_cast<double>(mode->htotal) * static_cast<double>(mode->vtotal))));
    c.name = CLatencyMemory::Name(m_latencyKey, mode->hdisplay, mode->vdisplay, milliHz,
                                  (mode->flags & DRM_MODE_FLAG_INTERLACE) != 0, way);
  }
  return c.name;
}

std::string CWinSystemGbmGLESContext::MeasuredWhere(CMeasuredLatency::Way way) const
{
  const auto* mode = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
  const char* const how =
      way == CMeasuredLatency::Way::WAITING ? "native Dolby Vision presented the way that waits"
      : way == CMeasuredLatency::Way::AHEAD ? "native Dolby Vision presented a frame ahead"
                                            : "the ordinary output";
  if (!mode || !mode->clock || !mode->htotal || !mode->vtotal)
    return how;
  return StringUtils::Format(
      "{}x{}{} at {:.3f} Hz, {}", mode->hdisplay, mode->vdisplay,
      (mode->flags & DRM_MODE_FLAG_INTERLACE) != 0 ? "i" : "",
      static_cast<double>(mode->clock) * 1000.0 /
          (static_cast<double>(mode->htotal) * static_cast<double>(mode->vtotal)),
      how);
}

const std::string& CWinSystemGbmGLESContext::LatencyMemory()
{
  if (!m_latencyMemoryRead)
  {
    m_latencyMemoryRead = true;
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto settings = component ? component->GetSettings() : nullptr;
    if (settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESLATENCY))
      m_latencyMemory = settings->GetString(CSettings::SETTING_VIDEOSCREEN_HADESLATENCY);
  }
  return m_latencyMemory;
}

void CWinSystemGbmGLESContext::VideoPictureChosen(int skipped, int waiting)
{
  if (!m_gpuPower)
    return;
  const double now =
      std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  if (const auto report = m_paceWindow.Chosen(now, skipped, waiting))
    m_gpuPower->Pace(*report);
}

void CWinSystemGbmGLESContext::VideoPicturesEnded()
{
  m_paceWindow.Restart();
  if (m_gpuPower)
    m_gpuPower->VideoEnded();
}

KODI::CLOCK_FIRST::Answer CWinSystemGbmGLESContext::ClockFirst(
    GPUPOWER::PaceReport::From from, bool down, bool behind, double late, double gpuMs)
{
  if (!m_gpuPower)
    return KODI::CLOCK_FIRST::Answer::NO;
  GPUPOWER::PaceReport report;
  report.from = from;
  report.behind = behind;
  report.lowers = down;
  report.late = late;
  report.gpuMs = gpuMs;
  return m_gpuPower->Waits(report);
}

KODI::CHROMA::CStepDown::Ask CWinSystemGbmGLESContext::ClockBefore(GPUPOWER::PaceReport::From from)
{
  return [this, from](const KODI::CHROMA::CStepDown::Window& w, bool down)
  { return ClockFirst(from, down, w.behind, static_cast<double>(w.lost + w.over) / w.frames, w.averageMs); };
}

void CWinSystemGbmGLESContext::GpuPowerPace(const CDVStepDown::Step& step)
{
  // (only a window that ended has something to say)
  if (!m_gpuPower || step.frames == 0)
    return;
  GPUPOWER::PaceReport report;
  report.from = GPUPOWER::PaceReport::From::BRIDGE;
  report.behind = step.behind;
  report.lowers = step.held;
  report.lowered = step.from > 0;
  report.late = step.presented ? static_cast<double>(step.lost) / step.presented : 0.0;
  report.gpuMs = step.averageMs;
  m_gpuPower->Pace(report);
}

double CWinSystemGbmGLESContext::MeasuredLatencyMs(bool clockSync)
{
  const auto way = MeasuredWay();
  const double period = DVRefreshPeriodMs();
  const std::string name = MeasuredName(way);
  int periods = 0;
  const bool known =
      !name.empty() && period > 0.0 && CLatencyMemory::Get(LatencyMemory(), name, periods);
  // (Hades: nothing measured for this mode with this GPU, driver and build: what was measured at its
  // other modes, or with the builds before at this one, until the frames of this video say it)
  int provisional = 0;
  const CLatencyMemory::From from =
      !known && !name.empty() && period > 0.0
          ? CLatencyMemory::Provisional(LatencyMemory(), name, provisional)
          : CLatencyMemory::From::NOTHING;
  const int applied = known ? CLatencyMemory::Taken(LatencyOn(), LatencyMemory(), name)
                      : from != CLatencyMemory::From::NOTHING && LatencyOn() ? provisional
                                                                             : 0;
  // (a refresh rate that is no whole multiple of the frame rate: the render manager's clock sync is off,
  // and the frames are put around their sound, CMeasuredLatency::Later(), where there is a measurement)
  const bool around =
      !clockSync && LatencyOn() && (known || from != CLatencyMemory::From::NOTHING);
  if (around != m_latencyAround)
  {
    m_latencyAround = around;
    if (around)
      CLog::Log(LOGINFO, "Video: the refresh rate is no whole multiple of the frame rate: the frames are "
                         "chosen half a refresh period sooner than what follows says, so that they start "
                         "around their sound and not all after it");
  }
  // (told when it changes: with each video, a mode, a way of presenting, or a seek that takes a
  // new measurement)
  if (!name.empty() && (name != m_latencyAppliedName || applied != m_latencyApplied))
  {
    m_latencyAppliedName = name;
    m_latencyApplied = applied;
    const double latency = LagLatencyMs();
    const char* const fromWhat = from == CLatencyMemory::From::THIS_KEY
                                     ? "with this GPU, driver and build at its other display modes"
                                     : "with the drivers or builds before at this display mode";
    if (applied != 0 && !known)
      CLog::Log(LOGINFO,
                "Video: frames are chosen {} refresh period{} ({:.1f} ms) {} than Kodi's display "
                "latency of {:.1f} ms says, at {}: nothing is measured there with this GPU, driver "
                "and build yet, so as measured {}, until the frames of this video are (\"Picture in "
                "step with its sound\" in Settings > Player > Videos turns it off)",
                std::abs(applied), std::abs(applied) == 1 ? "" : "s", std::abs(applied) * period,
                applied > 0 ? "later" : "sooner", latency, MeasuredWhere(way), fromWhat);
    else if (applied != 0)
      CLog::Log(LOGINFO,
                "Video: frames are chosen {} refresh period{} ({:.1f} ms) {} than Kodi's display "
                "latency of {:.1f} ms says, at {}: as measured with this GPU, driver and build, so "
                "that the picture goes out with its sound (\"Picture in step with its sound\" in "
                "Settings > Player > Videos turns it off)",
                std::abs(applied), std::abs(applied) == 1 ? "" : "s", std::abs(applied) * period,
                applied > 0 ? "later" : "sooner", latency, MeasuredWhere(way));
    else if (!known && from != CLatencyMemory::From::NOTHING && provisional != 0)
      CLog::Log(LOGINFO,
                "Video: Kodi's display latency of {:.1f} ms is taken as it is at {}, although the "
                "frames were measured {} to be chosen {} refresh period{} {}: \"Picture in step with "
                "its sound\" is off",
                latency, MeasuredWhere(way), fromWhat, std::abs(provisional),
                std::abs(provisional) == 1 ? "" : "s", provisional > 0 ? "later" : "sooner");
    else if (known && periods != 0)
      CLog::Log(LOGINFO,
                "Video: Kodi's display latency of {:.1f} ms is taken as it is at {}, although with "
                "this GPU, driver and build the frames were measured to be chosen {} refresh "
                "period{} {}: \"Picture in step with its sound\" is off",
                latency, MeasuredWhere(way), std::abs(periods), std::abs(periods) == 1 ? "" : "s",
                periods > 0 ? "later" : "sooner");
    else
      CLog::Log(LOGINFO, "Video: Kodi's display latency of {:.1f} ms is taken as it is at {}: {}",
                latency, MeasuredWhere(way),
                known ? "it was measured right with this GPU, driver and build"
                : from != CLatencyMemory::From::NOTHING
                    ? StringUtils::Format("nothing is measured there with this GPU, driver and "
                                          "build yet, and it was measured right {} (the frames of "
                                          "this video are measured)",
                                          fromWhat)
                    : std::string("nothing is measured with this GPU, driver and build yet (the "
                                  "frames of this video are)"));
  }
  return clockSync || around ? CMeasuredLatency::Later(clockSync, applied) * period : 0.0;
}

void CWinSystemGbmGLESContext::MeasuredAdd(CMeasuredLatency::Way way,
                                           int64_t modelNs,
                                           int64_t flipNs)
{
  if (modelNs <= 0 || flipNs <= 0)
    return;
  // (what was measured for another mode, resolution or GPU is another count)
  const std::string name = MeasuredName(way);
  auto& last = m_measuredName[static_cast<size_t>(way)];
  if (name != last)
  {
    m_measured.Reset(way);
    m_measuredJudged[static_cast<size_t>(way)] = 0;
    m_measuredUnclear[static_cast<size_t>(way)] = nullptr;
    last = name;
  }
  if (!name.empty())
    m_measured.Add(way, static_cast<double>(flipNs - modelNs) / 1e6, DVRefreshPeriodMs());
}

void CWinSystemGbmGLESContext::MeasuredJudge(bool now)
{
  const auto at = std::chrono::steady_clock::now();
  if (!now && at - m_measuredJudgedAt < std::chrono::seconds(2))
    return;
  m_measuredJudgedAt = at;
  for (size_t i = 0; i < static_cast<size_t>(CMeasuredLatency::Way::COUNT); ++i)
  {
    const auto way = static_cast<CMeasuredLatency::Way>(i);
    if (m_measured.Added(way) == m_measuredJudged[i] || m_measuredName[i].empty())
      continue;
    m_measuredJudged[i] = m_measured.Added(way);
    const CMeasuredLatency::Verdict v = m_measured.Judge(way);
    if (!v.clear)
    {
      if (v.frames >= CMeasuredLatency::SAMPLES)
        m_measuredUnclear[i] = v.why;
      continue;
    }
    m_measuredUnclear[i] = nullptr;
    const std::string& name = m_measuredName[i];
    m_latencyPending[name] = v.periods;
    if (!m_latencyTold.insert(name).second)
      continue;
    int before = 0;
    const bool known = CLatencyMemory::Get(LatencyMemory(), name, before);
    std::string then;
    if (v.periods == 0)
      then = "Kodi's latency is right";
    else if (!LatencyOn())
      then = StringUtils::Format("the frames would be chosen {} refresh period{} {} than it says, "
                                 "but \"Picture in step with its sound\" is off: kept for this "
                                 "GPU, driver and build, for when it is on",
                                 std::abs(v.periods), std::abs(v.periods) == 1 ? "" : "s",
                                 v.periods > 0 ? "later" : "sooner");
    else if (known && before == v.periods)
      then = StringUtils::Format("the frames are chosen {} refresh period{} {} than it says, as "
                                 "they are",
                                 std::abs(v.periods), std::abs(v.periods) == 1 ? "" : "s",
                                 v.periods > 0 ? "later" : "sooner");
    // (Hades: taken before this mode was measured, from what was measured elsewhere: kept now)
    else if (!known && m_latencyAppliedName == name && m_latencyApplied == v.periods)
      then = StringUtils::Format("the frames are chosen {} refresh period{} {} than it says, as "
                                 "they were taken from what was measured elsewhere: kept for this "
                                 "GPU, driver and build",
                                 std::abs(v.periods), std::abs(v.periods) == 1 ? "" : "s",
                                 v.periods > 0 ? "later" : "sooner");
    else
      then = StringUtils::Format("the frames are chosen {} refresh period{} {} than it says from "
                                 "the next video or seek on, and so with this GPU, driver and "
                                 "build from then on",
                                 std::abs(v.periods), std::abs(v.periods) == 1 ? "" : "s",
                                 v.periods > 0 ? "later" : "sooner");
    // (the latency that Kodi takes for that way: GetFrameLatencyAdjustment() as it is for it)
    const double latency =
        static_cast<double>(GetGfxContext().GetDisplayLatency()) -
        DVFrameLatencyAdjustmentMs(way != CMeasuredLatency::Way::ORDINARY,
                                   way == CMeasuredLatency::Way::AHEAD, DVRefreshPeriodMs());
    CLog::Log(
        LOGINFO,
        "Video: measured over {} frames at {}: by Kodi's display latency alone ({:.1f} ms) "
        "the picture would go out {:.1f} ms {} its sound ({:+.2f} refresh periods; the middle "
        "half of the frames within {:.1f} ms): {}",
        v.frames, MeasuredWhere(way), latency, std::fabs(v.meanMs),
        v.meanMs < 0 ? "before" : "after", v.meanMs / v.periodMs, v.spreadMs, then);
  }
}

bool CWinSystemGbmGLESContext::LatencyOn()
{
  if (!m_latencyOnRead)
  {
    m_latencyOnRead = true;
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto settings = component ? component->GetSettings() : nullptr;
    m_latencyOn = !settings ||
                  !settings->GetSetting(CSettings::SETTING_VIDEOPLAYER_HADESMEASUREDLATENCY) ||
                  settings->GetBool(CSettings::SETTING_VIDEOPLAYER_HADESMEASUREDLATENCY);
  }
  return m_latencyOn;
}

void CWinSystemGbmGLESContext::VideoLatencyCommit(bool newVideo)
{
  // (the setting as it is now, from here on: a change during a video takes effect here)
  m_latencyOnRead = false;
  LatencyOn();
  MeasuredJudge(true);
  std::string memory = LatencyMemory();
  for (const auto& [name, periods] : m_latencyPending)
  {
    int before = 0;
    if (!CLatencyMemory::Get(memory, name, before) || before != periods)
      memory = CLatencyMemory::Put(memory, name, periods);
  }
  m_latencyPending.clear();
  if (memory != m_latencyMemory)
  {
    m_latencyMemory = memory;
    // written with the other settings when Kodi stops
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto settings = component ? component->GetSettings() : nullptr;
    if (settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESLATENCY))
      settings->SetString(CSettings::SETTING_VIDEOSCREEN_HADESLATENCY, memory);
  }
  if (!newVideo)
    return;
  for (size_t i = 0; i < static_cast<size_t>(CMeasuredLatency::Way::COUNT); ++i)
  {
    if (m_measuredUnclear[i] && m_latencyTold.count(m_measuredName[i]) == 0)
      CLog::Log(LOGINFO,
                "Video: the frames of the video before did not tell clearly when they reached the "
                "screen against Kodi's display latency ({}, {} frames): nothing was kept of them",
                m_measuredUnclear[i], m_measured.Count(static_cast<CMeasuredLatency::Way>(i)));
    m_measuredUnclear[i] = nullptr;
  }
  m_measured.Reset();
  m_measuredJudged = {};
  m_measuredName = {};
  m_latencyTold.clear();
  m_latencyAppliedName.clear();
  m_latencyAround = false;
}

double CWinSystemGbmGLESContext::LagLatencyMs()
{
  return static_cast<double>(GetGfxContext().GetDisplayLatency()) -
         static_cast<double>(GetFrameLatencyAdjustment());
}

void CWinSystemGbmGLESContext::KeepAvOffset(const CPresentLag& av)
{
  if (const auto ms = av.WithoutSettingsMs(); ms)
    m_avOffsetMs = ms;
}

std::optional<double> CWinSystemGbmGLESContext::AvOffsetMs() const
{
  const auto ms = (NativeDVOutputInUse() ? m_dvAv : m_videoAv).WithoutSettingsMs();
  return ms ? ms : m_avOffsetMs;
}

void CWinSystemGbmGLESContext::VideoLagReport(bool ended)
{
  const auto now = std::chrono::steady_clock::now();
  if (m_videoLag.Count(CPresentLag::Way::ORDINARY) == 0)
  {
    m_videoLagSince = now;
    return;
  }
  if (!ended && now - m_videoLagSince < std::chrono::seconds(60))
    return;
  const std::string av = m_videoAv.AvText();
  CLog::Log(LOGINFO, "Video: in the last {} s, {}{}",
            std::chrono::duration_cast<std::chrono::seconds>(now - m_videoLagSince).count(),
            m_videoLag.Text(LagLatencyMs()), av.empty() ? "" : "; A/V: " + av);
  KeepAvOffset(m_videoAv);
  m_videoLag.Reset();
  m_videoAv.Reset();
  m_videoLagSince = now;
}

void CWinSystemGbmGLESContext::DVAheadWaited(bool late, double periodMs)
{
#if defined(EGL_ANDROID_native_fence_sync) && defined(EGL_KHR_fence_sync)
  // (only where frames ahead go by need, and can still be had: DVAheadWanted() read the mode with
  // the first frame of the transport)
  if (!m_eglFence || !m_dvAheadModeRead || m_dvAheadMode != CDVAhead::Mode::NEEDED ||
      m_dvAhead.Off())
    return;
  if (m_dvAhead.PresentedWaiting(late, periodMs) != CDVAhead::Change::NEEDED)
    return;
  if (m_dvAhead.QuickRuns())
    CLog::Log(LOGINFO,
              "DVBridge: frames presented the way that waits missed their refresh with a large "
              "part of them ({} and then {} of {} frames without GUI elements, in two runs of "
              "them in a row; GPU {:.1f} ms on average, of the {:.1f} ms of a refresh): "
              "presenting them a frame ahead is now called for",
              m_dvAhead.QuickMissedBefore(), m_dvAhead.QuickMissedLast(), CDVAhead::QUICK_WINDOW,
              m_dvAhead.Average(), periodMs);
  else if (m_dvAhead.SustainedRuns())
    CLog::Log(
        LOGINFO,
        "DVBridge: frames presented the way that waits missed their refresh all along, each time "
        "with a frame that took more GPU time than a refresh period ({} of the last {} runs of {} "
        "frames without GUI elements, {} frames late in them; GPU {:.1f} ms on average, of the "
        "{:.1f} ms of a refresh): a GPU at the edge of its time (a laptop's power limit, say). "
        "Presenting them a frame ahead is now called for: a frame has up to two refresh periods, "
        "and the GUI over the video comes a refresh later (the sound is kept in step)",
        m_dvAhead.SustainedCalledHits(), CDVAhead::SUSTAIN_RUNS, CDVAhead::MISS_WINDOW,
        m_dvAhead.SustainedCalledLate(), m_dvAhead.Average(), periodMs);
  else
    CLog::Log(LOGINFO,
              "DVBridge: frames presented the way that waits missed their refresh again and again "
              "({} and then {} of {} frames without GUI elements, in two of the last three runs of "
              "them; GPU {:.1f} ms on average, of the {:.1f} ms of a refresh): presenting them a "
              "frame ahead is now called for",
              m_dvAhead.MissedBefore(), m_dvAhead.MissedLast(), CDVAhead::MISS_WINDOW,
              m_dvAhead.Average(), periodMs);
#endif
}

void CWinSystemGbmGLESContext::FinishDVBridgeRendering()
{
  glFinish();
}

void CWinSystemGbmGLESContext::WaitDVBridgeFlip()
{
  DVAheadForgetFlip();
  // Hades: and the refresh with which a picture kept on the screen would have been flipped
  // (KeepDVBridgeFrame()), as the flip of that commit would have been waited for
  if (m_dvRepeatFlipPending)
  {
    uint32_t reached = 0;
    WaitDVBridgeVBlank(true, m_dvRepeatFlip, reached);
    m_dvRepeatFlipPending = false;
  }
  if (!m_dvAheadPending)
    return;
  if (const int flip = m_DRM->TakeOutFenceFd(); flip >= 0 && WaitFence(flip, DV_FLIP_WAIT_MS))
    m_dvAheadPending = false;
}

bool CWinSystemGbmGLESContext::WaitDVBridgeVBlank(bool absolute,
                                                  uint32_t sequence,
                                                  uint32_t& reached) const
{
  // The legacy vblank ioctl, which takes the index of the CRTC (the high-CRTC form, for any
  // index); the kernel answers a sequence that has passed at once, and gives up after 3 s.
  const CDRMCrtc* crtc = m_DRM ? m_DRM->GetCrtc() : nullptr;
  if (!crtc)
  {
    errno = ENODEV; // (Hades: what failed, for CDVRepeatKeep)
    return false;
  }
  drmVBlank vblank{};
  vblank.request.type = static_cast<drmVBlankSeqType>(
      (absolute ? DRM_VBLANK_ABSOLUTE : DRM_VBLANK_RELATIVE) |
      ((crtc->GetOffset() << DRM_VBLANK_HIGH_CRTC_SHIFT) & DRM_VBLANK_HIGH_CRTC_MASK));
  vblank.request.sequence = sequence;
  if (drmWaitVBlank(m_DRM->GetFileDescriptor(), &vblank) != 0)
    return false;
  reached = vblank.reply.sequence;
  return true;
}

bool CWinSystemGbmGLESContext::DVKeepsPicture(const DVPicture& frame) const
{
  // The frame on the screen was presented (and is no other one: what changes it, or the output,
  // forgets it), and was drawn from the same picture, at the same place, with nothing over it,
  // the way and at the fidelity step-down level that this one would be drawn: then this one
  // would be the same bytes, metadata
  // included (dvbridge_dv_metadata(): a picture of the same time gives the same payload, and the
  // same metadata id). Not when the next commit would carry more than a frame (properties that
  // Kodi has set since, a modeset), nor while the output is off.
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  // (Hades: and the part of the picture drawn: a zoom changed in a pause is another frame)
  const auto same = [](const dvbridge_geometry& a, const dvbridge_geometry& b)
  { return DVBRIDGE::SameGeometry(a, b); };
  // (Hades: and only while something can pace it: CDVRepeatKeep)
  return m_dvKeepRepeats && m_dvKeep.Way(m_dvAheadShown) != CDVRepeatKeep::Pace::NONE &&
         frame.valid && frame.serial != 0 && frame.clean && m_dvShown.valid && m_dvShown.clean &&
         m_dvShown.serial == frame.serial && m_dvShown.layered == frame.layered &&
         m_dvShown.allowPacked == frame.allowPacked && m_dvShown.step == frame.step &&
         same(m_dvShown.geometry, frame.geometry) && m_dvSignalling && !m_dvEndDeferred &&
         m_outputHandover.TransportOn() && drm && drm->IsActive() && !drm->HasPendingRequest();
}

void CWinSystemGbmGLESContext::DVRepeatDrawn(const DVPicture& frame)
{
  // Hades: the picture on the screen, at the same place, is drawn again: why it was not kept
  // (DVKeepsPicture(), in that order), for the line of every 10 s
  const auto& a = m_dvShown.geometry;
  const auto& b = frame.geometry;
  if (!frame.valid || frame.serial == 0 || !m_dvShown.valid || m_dvShown.serial != frame.serial ||
      a.source_width != b.source_width || a.source_height != b.source_height || a.x != b.x ||
      a.y != b.y || a.width != b.width || a.height != b.height)
    return;
  using Reason = CDVRepeatKeep::Reason;
  Reason why = Reason::OUTPUT;
  if (!m_dvKeepRepeats)
    why = Reason::SETTING;
  else if (m_dvKeep.Way(m_dvAheadShown) == CDVRepeatKeep::Pace::NONE)
    why = Reason::NO_VBLANK;
  else if (!frame.clean || !m_dvShown.clean)
    why = Reason::DRAWN_OVER;
  else if (m_dvShown.layered != frame.layered || m_dvShown.allowPacked != frame.allowPacked ||
           m_dvShown.step != frame.step)
    why = Reason::OTHER_WAY;
  m_dvStats.notKept[static_cast<size_t>(why)]++;
}

void CWinSystemGbmGLESContext::KeepDVBridgeFrame()
{
  // Hades: instead of drawing the picture on the screen again, and committing it again, the
  // screen keeps it; the loop goes on as the commit of that frame would have had it go on:
  //  - presented the way that waits (the frame before was): the commit would have returned with
  //    the next refresh;
  //  - presented a frame ahead: it would have waited first for the flip of the frame before
  //    (that one's out-fence, or a refresh of a picture kept before it), and returned at once,
  //    its own flip to come with the next refresh, which the commit after it would wait for.
  //    The picture that a frame shows stays one refresh later than it was drawn, as the render
  //    manager has it chosen (GetFrameLatencyAdjustment()).
  // What cannot be paced so (the vblank ioctl fails, the flip of the frame before does not come)
  // forgets the frame on the screen: the next frame is drawn and presented as before, which deals
  // with it.
  const auto start = std::chrono::steady_clock::now();
  bool paced = true;
  uint32_t now = 0;
  if (m_dvAheadPending)
  {
    int64_t flippedNs = 0;
    const int flipBefore = m_DRM->TakeOutFenceFd();
    paced = flipBefore >= 0 && WaitFence(flipBefore, DV_FLIP_WAIT_MS, &flippedNs);
    if (paced)
    {
      DVAheadFlipped(flippedNs);
      m_dvAheadPending = false;
    }
  }
  // Hades: why it could not be kept, if it could not (the line of every 10 s); and a commit of the
  // same picture that waits for its flip in place of the vblanks, where it is asked for and the
  // frame on the screen was presented the way that waits (CDVRepeatKeep)
  auto why = CDVRepeatKeep::Reason::FLIP;
  const bool flipped = paced;
  const bool byCommit = m_dvKeep.Way(m_dvAheadShown) == CDVRepeatKeep::Pace::COMMIT;
  int vblankError = 0;
  if (byCommit)
  {
    if (paced && !FlipDVBridgeAgain(m_outputHandover))
    {
      paced = false;
      why = CDVRepeatKeep::Reason::COMMIT;
      m_dvKeep.CommitFailed();
      CLog::Log(LOGWARNING,
                "DVBridge: the commit that kept a picture on the screen was refused; {}",
                m_dvKeep.DeviceHasNoVBlank()
                    ? "pictures that repeat are drawn again in the rest of this native output"
                    : "the vblanks pace the pictures kept in the rest of this native output");
    }
  }
  else
  {
    if (paced && m_dvRepeatFlipPending)
      paced = WaitDVBridgeVBlank(true, m_dvRepeatFlip, now);
    m_dvRepeatFlipPending = false;
    paced = paced && WaitDVBridgeVBlank(false, 0, now);
    if (paced && m_dvAheadShown)
    {
      m_dvRepeatFlip = now + 1;
      m_dvRepeatFlipPending = true;
      ++m_dvAheadRepeats;
    }
    else if (paced)
      paced = WaitDVBridgeVBlank(true, now + 1, now);
    vblankError = errno;
  }
  if (!paced && flipped && !byCommit)
  {
    // Hades: the vblanks cannot be waited for: the pictures that repeat are drawn again from now
    // on, as in 1.0 RC1, instead of every one of them presenting nothing and drawing the next
    // pass late (nvidia-drm has no vblank with its defaults)
    why = CDVRepeatKeep::Reason::NO_VBLANK;
    if (m_dvKeep.VBlankFailed(vblankError))
      CLog::Log(LOGINFO, "DVBridge: the vblanks of the output cannot be waited for ({}): {}",
                strerror(vblankError),
                m_dvKeep.DeviceHasNoVBlank()
                    ? "the driver has none (until Kodi is started again); a picture that repeats "
                      "after a frame presented the way that waits is kept by committing it again, "
                      "its commit waiting for its flip, and one after a frame presented a frame "
                      "ahead is drawn again every refresh"
                    : "a picture that repeats is drawn again every refresh, for the rest of this "
                      "native output");
  }
  if (!paced)
  {
    m_dvStats.notKept[static_cast<size_t>(why)]++;
    // (not counted either way: the next frame is presented, and tells)
    m_dvShown = {};
    m_dvRepeatFlipPending = false;
    DVAheadForgetFlip();
    // (as when nothing is prepared: nothing has paced this pass)
    KODI::TIME::Sleep(10ms);
    return;
  }
  // Counted as a presentation of that picture: it is shown for this refresh
  const auto end = std::chrono::steady_clock::now();
  const double presentMs = std::chrono::duration<double, std::milli>(end - start).count();
  // Hades: a commit that kept it is a frame whose flip the display shows, or does not
  // (CDVPresentStall): it changed nothing but the picture
  if (byCommit)
  {
    if (DVPresentStalled(true, presentMs, false))
      return;
    m_dvStats.keptByCommit++;
    // Hades: a commit of the same picture that comes back long before a refresh paced nothing
    // (CDVRepeatKeep::CommitTook())
    if (const double periodMs = DVRefreshPeriodMs(); m_dvKeep.CommitTook(presentMs, periodMs))
      CLog::Log(LOGWARNING,
                "DVBridge: commits that kept a picture on the screen came back without waiting for "
                "a refresh ({:.1f} ms of {:.1f}); pictures that repeat are {} in the rest of this "
                "native output",
                presentMs, periodMs,
                m_dvKeep.DeviceHasNoVBlank() ? "drawn again" : "paced by the vblanks");
  }
  m_dvStats.presentSumMs += presentMs;
  m_dvStats.presentMaxMs = std::max(m_dvStats.presentMaxMs, presentMs);
  if (const double periodMs = DVRefreshPeriodMs(); periodMs > 0 && presentMs > 1.5 * periodMs)
    m_dvStats.late++;
  if (m_dvStats.hasLastShown)
    m_dvStats.gapMaxMs = std::max(
        m_dvStats.gapMaxMs, std::chrono::duration<double, std::milli>(end - m_dvStats.lastShown).count());
  m_dvStats.lastShown = end;
  m_dvStats.hasLastShown = true;
  m_dvStats.shown++;
  m_dvStats.kept++;
  if (m_dvBridge)
  {
    const auto& detail = m_dvBridge->GetPresentedDetail();
    m_dvStats.fel += detail.fel ? 1 : 0;
    m_dvStats.felWithoutLayer += detail.felWithoutLayer ? 1 : 0;
    m_dvStats.reshaped += detail.composed == DVBRIDGE_COMPOSED_RESHAPING ? 1 : 0;
    m_dvStats.ipt += detail.transport == 0 && detail.ipt ? 1 : 0;
    m_dvStats.ycc += detail.transport == 0 && !detail.ipt && detail.signalColorSpace == 0 ? 1 : 0;
  }
  if (m_dvSignalling && end - m_dvStats.start >= std::chrono::seconds(10))
    LogDVStats("last 10 s");
  DVBridgeFrameShown(true, m_dvFramePts);
}

bool CWinSystemGbmGLESContext::DVVerifyOn()
{
  // Hades: <video><dvverify>N</dvverify></video> in advancedsettings.xml, read for each native
  // output: at most N of its frames are checked. Without it nothing of the check is made.
  // (Hades: 3840x2160 alone: the check compares with another way of drawing, which 1920x1080 lacks)
  if (m_dvRaster.width != DVBRIDGE::TRANSPORT_WIDTH)
    return false;
  if (!m_dvVerifyRead)
  {
    m_dvVerifyRead = true;
    const auto component = CServiceBroker::GetSettingsComponent();
    const auto advanced = component ? component->GetAdvancedSettings() : nullptr;
    const int budget = advanced ? std::max(advanced->m_videoDVVerify, 0) : 0;
    m_dvVerify.Start(static_cast<unsigned int>(budget));
    m_dvVerifyPending = false;
    m_dvVerifyShownCopied = false;
    m_dvVerifyIdentical = m_dvVerifyDiffering = m_dvVerifyLost = 0;
    if (budget > 0)
    {
      if (m_dvBridge && m_dvBridge->VerifyBegin())
        CLog::Log(LOGINFO,
                  "DVBridge: dvverify: up to {} frames of this native output are checked against "
                  "the same picture drawn once more with every optimisation that must not change "
                  "its bytes turned off (advancedsettings.xml, dvverify). A check costs a second "
                  "render and a copy of the transport; frames that keep a picture on the screen "
                  "are checked where they come",
                  budget);
      else
      {
        CLog::Log(LOGWARNING, "DVBridge: dvverify: what the check needs could not be made (GPU "
                              "memory): no frame of this native output is checked");
        m_dvVerify.Start(0);
      }
    }
  }
  return m_dvVerify.On();
}

bool CWinSystemGbmGLESContext::DVVerifyTake(
    bool kept, bool clean, bool direct, bool residual, bool bars, double pts, bool source)
{
  CDVVerify::Refresh refresh;
  refresh.kept = kept;
  refresh.clean = clean;
  refresh.level = m_dvStepLevel;
  refresh.kind = CDVVerify::Kind(direct, residual, m_dvStepLevel, bars, kept, source);
  // room for a second render: twice the GPU time of a frame (on average, as last measured) within
  // three quarters of what a frame has (a refresh; two when frames are presented a frame ahead)
  const double period = DVRefreshPeriodMs();
  const double average = m_dvAhead.Average();
  refresh.room = average > 0 && period > 0 &&
                 2 * average <= 0.75 * period * (m_dvAheadShown ? 2.0 : 1.0);
  refresh.copied = m_dvVerifyShownCopied;
  const auto why = m_dvVerify.Take(refresh, m_dvBridge->VerifyWaiting() < DVBRIDGE_VERIFY_SLOTS);
  if (why == CDVVerify::Why::NONE)
    return false;
  m_dvVerifyFrame = {why, m_dvVerify.Made(), direct, kept, residual, bars, m_dvStepLevel, pts};
  return true;
}

void CWinSystemGbmGLESContext::DVVerifyCompared(const DVVerifyCheck& check)
{
  // (no more than DVBRIDGE_VERIFY_SLOTS wait, with numbers one after another)
  m_dvVerifyWaiting[check.number % m_dvVerifyWaiting.size()] = check;
}

void CWinSystemGbmGLESContext::DVVerifyCollect(unsigned int timeoutMs)
{
  if (!m_dvBridge || !m_dvBridge->Verifying())
    return;
  for (;;)
  {
    dvbridge_verify_result result{};
    const int got = m_dvBridge->VerifyTake(result, timeoutMs);
    if (got == 0 || got == -1)
      return;
    if (got < 0)
    {
      ++m_dvVerifyLost;
      CLog::Log(LOGWARNING, "DVBridge: dvverify: a check gave no result (the GPU did not answer)");
      continue;
    }
    const DVVerifyCheck& check = m_dvVerifyWaiting[result.tag % m_dvVerifyWaiting.size()];
    const std::string what = StringUtils::Format(
        "{}; {}{}, {}, fidelity step-down level {}{}; the picture at {:.3f} s",
        CDVVerify::Name(check.why), check.direct ? "drawn directly" : "composed",
        check.kept ? ", kept on the screen" : "",
        check.residual ? "with the residual of its enhancement layer" : "without a residual",
        check.level, check.bars ? ", with bars" : "", check.pts / DVD_TIME_BASE);
    if (!result.differing)
    {
      ++m_dvVerifyIdentical;
      CLog::Log(LOGINFO, "DVBridge: dvverify: frame {} identical ({})", check.number, what);
      continue;
    }
    ++m_dvVerifyDiffering;
    std::string where;
    for (unsigned int i = 0; i < result.listed; ++i)
      where += StringUtils::Format("{}{},{}{}: sent {:06x}, reference {:06x}", i ? "; " : "",
                                   result.first[i].x, result.first[i].y,
                                   result.first[i].metadata ? " (a metadata bit)" : "",
                                   result.first[i].sent, result.first[i].reference);
    CLog::Log(LOGWARNING,
              "DVBridge: dvverify: frame {} DIFFERS: {} pixels in {} blocks of 16x16, the largest "
              "difference {} codes of 4096; the first of the first blocks at {} ({})",
              check.number, result.differing, result.blocks, result.largest, where, what);
  }
}

void CWinSystemGbmGLESContext::DVVerifyEnd()
{
  if (!m_dvVerifyRead)
    return;
  m_dvVerifyRead = false;
  if (m_dvBridge && m_dvBridge->Verifying())
  {
    DVVerifyCollect(2000);
    CLog::Log(LOGINFO,
              "DVBridge: dvverify: {} frames of this native output checked: {} identical, {} "
              "differing, {} without a result; {} checks could not be made (the frame was drawn "
              "another way than its reference, or the reference could not be drawn)",
              m_dvVerifyIdentical + m_dvVerifyDiffering + m_dvVerifyLost, m_dvVerifyIdentical,
              m_dvVerifyDiffering, m_dvVerifyLost, m_dvVerify.MissedChecks());
    m_dvBridge->VerifyEnd();
  }
  m_dvVerify.Start(0);
  m_dvVerifyPending = false;
  m_dvVerifyShownCopied = false;
}

void CWinSystemGbmGLESContext::LogDVStats(const char* period)
{
  const unsigned int attempts = m_dvStats.shown + m_dvStats.notShown;
  // Hades: the ioctls of the commits of the frames (CDVFrameTest): the tests that the first ones
  // after a modeset still have, which the ones after them no longer spend, and the commits that did
  // not wait for their flip
  std::string ioctls;
  if (const auto atomic = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
  {
    const auto io = atomic->TakeDVFrameIoctls();
    if (io.tested + io.untested > 0)
      ioctls = StringUtils::Format(
          "; commits of frames: {} tested first (the test {:.2f} ms on average, the longest {:.2f} "
          "ms), {} without a test",
          io.tested, io.tested ? io.testSumMs / io.tested : 0.0, io.testMaxMs, io.untested);
    if (io.quick > 0)
      ioctls += StringUtils::Format(", {} that did not wait for their flip ({:.2f} ms on average, "
                                    "the longest {:.2f} ms)",
                                    io.quick, io.quickSumMs / io.quick, io.quickMaxMs);
  }
  // Hades: when the flips came against the player's clock, per way (CPresentLag)
  // Hades: the A/V offset of each way, a line of its own (CPresentLag::AvText())
  if (const std::string av = m_dvAv.AvText(); !av.empty())
    CLog::Log(LOGINFO, "DVBridge: A/V in the {}: {}", period, av);
  KeepAvOffset(m_dvAv);
  m_dvAv.Reset();
  if (const std::string lag = m_dvLag.Text(LagLatencyMs()); !lag.empty())
    ioctls += "; " + lag;
  // Hades: the transport of the frames shown: in IPT-PQ-c2 (as licensed players send it) or the
  // composer's YCbCr (as composed, or at the last level of the fidelity step-down)
  if (m_dvStats.ipt || m_dvStats.ycc)
    ioctls = StringUtils::Format("; transport: {} presentations in IPT-PQ-c2, {} in the composer's "
                                 "YCbCr",
                                 m_dvStats.ipt, m_dvStats.ycc) +
             ioctls;
  // Hades: pictures that the composer of CCM 001 did not compose (libplacebo logs why)
  if (m_dvStats.reshaped)
    ioctls = StringUtils::Format("; {} presentations of pictures composed by libplacebo's reshaping, "
                                 "not as ETSI GS CCM 001 composes them",
                                 m_dvStats.reshaped) +
             ioctls;
  // Hades: the seeks, whose first frames are left out of the figures above (CSeekTrace)
  if (m_dvStats.seeks)
    ioctls += StringUtils::Format(
        "; {} seeks, left out of the gaps, the presentations over 1.5 refresh periods, the times "
        "between flips and those against the player's clock (from asking for each to its first "
        "frame: the longest {:.0f} ms)",
        m_dvStats.seeks, m_dvStats.seekMaxMs);
  // Hades: the pictures whose layers could not be imported, which kodi.log folds into "Skipped N
  // duplicate messages" after the first warning of each kind
  const unsigned int baseFailed = m_dvBaseImportFailures.exchange(0, std::memory_order_relaxed);
  const unsigned int layerFailed = m_dvBridge ? m_dvBridge->TakeLayerImportFailures() : 0;
  if (baseFailed || layerFailed)
    ioctls += StringUtils::Format(
        "; layers that could not be imported: the base layer {} times (the picture not drawn), the "
        "enhancement layer {} times (the picture drawn without it)",
        baseFailed, layerFailed);
  // Hades: the frames whose GUI the packer composited itself (video/dvguiinplace)
  if (m_dvStats.guiInPlace)
    ioctls += StringUtils::Format("; {} frames with GUI elements composited by the packer, from "
                                  "the GUI texture (video/dvguiinplace)",
                                  m_dvStats.guiInPlace);
  // Hades: of the frames presented a frame ahead with something drawn over the picture, those whose
  // active area sent took the box of what is drawn as measured, and as supposed while the mask of a
  // new GUI was not back (DVCoverBox())
  if (m_dvStats.coverMeasured || m_dvStats.coverSupposed)
    ioctls +=
        StringUtils::Format("; {} frames ahead with something drawn over the picture took the "
                            "bars into the active area sent as far as it was drawn: measured "
                            "in {}, supposed in {} (its tile mask not back yet)",
                            m_dvStats.coverMeasured + m_dvStats.coverSupposed,
                            m_dvStats.coverMeasured, m_dvStats.coverSupposed);
  // Hades: which frames had something over the picture, and why (CDVGuiReuse)
  auto* const gui = CServiceBroker::GetGUI();
  ioctls += m_dvGuiReuse.Line(gui ? gui->GetWindowManager().GetActiveWindowOrDialog() : -1);
  m_dvLag.Reset();
  // Hades: the GPU time of each pass, of the frames that were timed (one in PASS_SAMPLE_EVERY; every
  // one where advancedsettings.xml asks for it: dvpasstimes)
  std::vector<dvbridge_pass_time> passes;
  if (m_dvBridge)
    passes = m_dvBridge->TakePassTimes(CDVPassTimes::LOGGED);
  const unsigned int passEvery = m_dvBridge ? m_dvBridge->PassSampleEvery() : 1;
  CLog::Log(LOGINFO,
            "DVBridge: {}: {} frames shown ({} of them keeping the picture on the screen, which "
            "was not drawn again), {} not shown, {} composed with GUI elements; "
            "prepare avg {:.1f} ms max {:.1f} ms; present avg {:.1f} ms max {:.1f} ms; "
            "longest gap between shown frames {:.1f} ms; {} presentations over 1.5 refresh periods; "
            "{} frames presented a frame ahead ({} times between the flips of two of them in a "
            "row known, the longest {:.1f} ms, {} over 1.5 refresh periods); "
            "GPU avg {:.1f} ms max {:.1f} ms over {} frames at fidelity step-down {} (without "
            "GUI elements, the video playing: {:.1f} ms over {} drawn directly, {:.1f} ms over {} "
            "composed; {} frames "
            "with the picture standing still); {} renderer flushes, {} buffer discards "
            "(seeks, stream changes, decoder resets); FEL residual reconstructed on {} "
            "presentations, {} FEL presentations without it; "
            "{} pictures that were on the screen drawn again{}{}{}{}",
            period, m_dvStats.shown, m_dvStats.kept, m_dvStats.notShown, m_dvStats.withGui,
            m_dvStats.prepared ? m_dvStats.prepareSumMs / m_dvStats.prepared : 0.0,
            m_dvStats.prepareMaxMs, attempts ? m_dvStats.presentSumMs / attempts : 0.0,
            m_dvStats.presentMaxMs, m_dvStats.gapMaxMs, m_dvStats.late, m_dvStats.ahead,
            m_dvStats.flips, m_dvStats.flipGapMaxMs, m_dvStats.flipsLate,
            m_dvStats.gpuFrames ? m_dvStats.gpuSumMs / m_dvStats.gpuFrames : 0.0, m_dvStats.gpuMaxMs,
            m_dvStats.gpuFrames,
            DVStepText(m_dvStats.stepLow, m_dvStats.stepHigh, m_dvStepForced >= 0),
            m_dvStats.gpuDirectFrames ? m_dvStats.gpuDirectSumMs / m_dvStats.gpuDirectFrames : 0.0,
            m_dvStats.gpuDirectFrames,
            m_dvStats.gpuComposedFrames ? m_dvStats.gpuComposedSumMs / m_dvStats.gpuComposedFrames
                                        : 0.0,
            m_dvStats.gpuComposedFrames, m_dvStats.still, m_dvStats.flushes,
            m_dvDiscards.exchange(0, std::memory_order_relaxed), m_dvStats.fel,
            m_dvStats.felWithoutLayer, CDVRepeatKeep::Describe(m_dvStats.notKept),
            m_dvKeep.ByCommit() || m_dvStats.keptByCommit
                ? StringUtils::Format("; {} of the pictures kept were committed again",
                                      m_dvStats.keptByCommit)
                : std::string(),
            ioctls, CDVPassTimes::Line(passes, passEvery),
            // Hades: the GPU's clock in this span, and its power profile (GPUPOWER)
            m_gpuPower ? m_gpuPower->TakeClockText() : std::string());
  m_dvLastWindow.valid = true;
  m_dvLastWindow.passes = CDVPassTimes::Compact(passes);
  m_dvLastWindow.shown = m_dvStats.shown;
  m_dvLastWindow.notShownBefore = m_dvLastWindow.notShown;
  m_dvLastWindow.notShown = m_dvStats.notShown;
  m_dvLastWindow.gapMaxMs = m_dvStats.gapMaxMs;
  m_dvLastWindow.l1Changes = m_dvBridge ? m_dvBridge->TakeL1Changes() : 0;
  m_dvLastWindow.fel = m_dvStats.fel;
  m_dvLastWindow.felWithoutLayer = m_dvStats.felWithoutLayer;
  m_dvLastWindow.gpuMs =
      m_dvStats.gpuFrames ? m_dvStats.gpuSumMs / m_dvStats.gpuFrames : -1.0;
  // (Hades: kept from the span before where this one had no frame of the film alone; as many as a second
  // of film, as the first ones after a menu are of a clock that is still going up)
  if (const unsigned int film = m_dvStats.gpuDirectFrames + m_dvStats.gpuComposedFrames; film >= 24)
    m_dvLastWindow.gpuFilmMs =
        (m_dvStats.gpuDirectSumMs + m_dvStats.gpuComposedSumMs) / film;
  m_dvLastWindow.periodMs = DVRefreshPeriodMs();
  // Keep measuring the gap across the period boundary.
  const auto lastShown = m_dvStats.lastShown;
  const bool hasLastShown = m_dvStats.hasLastShown;
  m_dvStats = {};
  m_dvStats.start = std::chrono::steady_clock::now();
  m_dvStats.lastShown = lastShown;
  m_dvStats.hasLastShown = hasLastShown;
}

bool CWinSystemGbmGLESContext::DVPresentStalled(bool plain, double presentMs, bool ahead)
{
  const unsigned int stalls = m_dvPresentStall.Stalls();
  const auto verdict = m_dvPresentStall.Presented(plain, presentMs, ahead);
  if (verdict == CDVPresentStall::Verdict::NONE)
    return false;
  if (verdict == CDVPresentStall::Verdict::STALLED)
  {
    CLog::Log(LOGWARNING,
              "DVBridge: a frame of native Dolby Vision output was taken but took {:.0f} ms to be "
              "shown (its flip did not come; the driver gave up waiting for it): native output "
              "ends if the next one does too",
              presentMs);
    return false;
  }
  CLog::Log(LOGERROR,
            "DVBridge: a frame of native Dolby Vision output took {:.0f} ms to be shown, after {} "
            "that took over {:.0f} ms: their flips do not come, and the display shows nothing new",
            presentMs, stalls, CDVPresentStall::STALL_MS);
  // As for frames that cannot be shown (DVBridgeFrameShown()): the ordinary output now, and the
  // renderer is configured again for it with the next picture
  m_dvFailedFrames = 0;
  m_dvRefusedRun.Reset();
  m_dvShownTime = {};
  m_dvLastShownPts = DVD_NOPTS_VALUE;
  m_dvWorked = false;
  DisableNativeDVOutput("its frames did not reach the display: their flips did not come");
  if (m_outputHandover.HoldsOutput())
    EndDVBridge();
  return true;
}

void CWinSystemGbmGLESContext::DVBridgeFrameShown(bool shown,
                                                  double pts,
                                                  unsigned int tunnelSerial,
                                                  bool refused)
{
  // Give up only on a sustained failure: 24 frames in a row that could not be shown, over at
  // least two seconds, so that a short hiccup (start, seek) never disables native output.
  // Hades: or two seconds in which the driver refused every commit, also of one picture
  // (CDVRefusedRun)
  constexpr unsigned int minFailedFrames = 24;
  constexpr auto minFailureTime = std::chrono::seconds(2);
  // Hades: a frame not drawn because native output is left for the link is no failure of it
  if (!shown && m_dvNativeRelink.Holds(SteadyNowNs() / 1000000, m_dispReset))
    return;
  if (shown)
  {
    m_dvFailedFrames = 0;
    m_dvRefusedRun.Reset();
    m_dvLastFailedPts = DVD_NOPTS_VALUE;
    m_tunnelLastFailed = 0;
    if (tunnelSerial || m_outputHandover.HeldHdr10Tunnel())
      return; // A working HDR tunnel says nothing about Dolby Vision retries.
    // Hades: the light of this picture, for the graph of the player information
    if (m_dvBridge && m_dvBridge->GetPresentedDetail().valid)
    {
      const auto& l1 = m_dvBridge->GetPresentedDetail().l1; // (min, avg, max)
      m_lightSeen.Picture(l1[2], l1[1]);
    }
    // A minute of playback shown natively (the time between distinct frames, at most 100 ms each,
    // so a pause does not count; a few frames that could not be shown do not start it again):
    // native output works, and a later failure waits only for the next video.
    if (!m_dvWorked && pts != DVD_NOPTS_VALUE && pts != m_dvLastShownPts)
    {
      const auto now = std::chrono::steady_clock::now();
      if (m_dvLastShownPts != DVD_NOPTS_VALUE)
        m_dvShownTime += std::min<std::chrono::steady_clock::duration>(
            now - m_dvLastShownAt, std::chrono::milliseconds(100));
      m_dvLastShownPts = pts;
      m_dvLastShownAt = now;
      if (m_dvShownTime >= std::chrono::minutes(1))
      {
        m_dvWorked = true;
        DVOutputWorked();
      }
    }
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  const bool refusing =
      refused && m_dvRefusedRun.Refused(std::chrono::duration_cast<std::chrono::milliseconds>(
                                            now.time_since_epoch())
                                            .count());
  // Count the same picture only once, even when its time is missing. Two pictures
  // on opposite sides of a seek may have the same timestamp but different serials.
  const bool same = m_dvFailedFrames && (tunnelSerial ? tunnelSerial == m_tunnelLastFailed
                                                      : !m_tunnelLastFailed && pts != DVD_NOPTS_VALUE &&
                                                            pts == m_dvLastFailedPts);
  if (same && !refusing)
    return;
  m_tunnelLastFailed = tunnelSerial;
  m_dvLastFailedPts = pts;
  const bool tunnel = tunnelSerial || m_outputHandover.HeldHdr10Tunnel();
  if (!same)
  {
    if (tunnel)
      Hdr10TunnelGuardFrame(0.0, true);
    if (m_dvFailedFrames++ == 0)
      m_dvFirstFailedFrame = now;
  }
  // Frames that cannot be shown, three in a row, start the minute of working output again.
  if (m_dvFailedFrames >= 3)
  {
    m_dvShownTime = {};
    m_dvLastShownPts = DVD_NOPTS_VALUE;
  }
  if ((!refusing &&
       (m_dvFailedFrames < minFailedFrames || now - m_dvFirstFailedFrame < minFailureTime)) ||
      (tunnel ? Hdr10TunnelDisabled() : NativeDVOutputDisabled()))
    return;
  // (Hades: whether the driver refused the last of them: the tunnel has another try then)
  const bool byDriver = m_dvRefusedRun.Any();
  m_dvFailedFrames = 0;
  m_dvRefusedRun.Reset();
  m_dvShownTime = {};
  m_dvLastShownPts = DVD_NOPTS_VALUE;
  m_dvWorked = false;
  if (tunnel)
  {
    DisableHdr10Tunnel(byDriver ? "the driver refused its frames for two seconds"
                                : "its frames could not be shown for two seconds",
                       nullptr, byDriver);
    if (m_outputHandover.HoldsOutput())
      EndDVBridge();
    return;
  }
  // (Hades: with the code of the bridge's reason, where it has one: a base layer in BT.1886 whose
  // picture could not be composed as ETSI GS CCM 001 clause 5.5 says, or one in HLG whose picture
  // could not be composed as one in SMPTE ST 2084)
  const char* code = m_dvBridge ? m_dvBridge->RefusalCode() : nullptr;
  const bool hlg = code && std::string_view(code) == "hlgbase";
  DisableNativeDVOutput(!code ? "Dolby Vision frames could not be shown for two seconds"
                        : hlg ? "Dolby Vision frames could not be shown for two seconds: their base "
                                "layer is in HLG, and their pictures could not be composed as ETSI "
                                "GS CCM 001 composes a base layer in SMPTE ST 2084 (the libplacebo "
                                "lines above say why)"
                              : "Dolby Vision frames could not be shown for two seconds: their base "
                                "layer is SDR (BT.1886), and their pictures could not be composed as "
                                "ETSI GS CCM 001 clause 5.5 says (the libplacebo lines above say why)",
                        code);
  // Restore the ordinary output now; the renderer is reconfigured with the next picture.
  if (m_outputHandover.HoldsOutput())
    EndDVBridge();
}

bool CWinSystemGbmGLESContext::DestroyWindowSystem()
{
  // Hades: the menus in HDR10 end with the window system (CHdr10Menus)
  Hdr10MenusEnd("Kodi's window system ends", false);
  SdrMenusEnd();
  if (!EndDVBridge(false))
    return false;
  // (Hades: the measurement's GL objects, with the context they were made in)
  m_dvMeasure.reset();
  m_dvL5Measure.reset();
  m_dvL5InFlight = 0;
  m_dvBridge.reset();
  EndDVConversion();
  ReleaseGuiComposite();
  return CWinSystemGbmEGLContext::DestroyWindowSystem();
}
#else
bool CWinSystemGbmGLESContext::OutputMoveBlocked() const
{
  return CWinSystemGbm::OutputMoveBlocked() || m_guiCompositing || m_flipOutputOff;
}

bool CWinSystemGbmGLESContext::SetStereoModeInPlace(RESOLUTION_INFO& res)
{
  // (Hades: as with native Dolby Vision, above)
  if (m_flipOutputOff || !CWinSystemGbm::SetStereoModeInPlace(res))
    return false;
  CRenderSystemGLES::ResetRenderSystem(res.iWidth, res.iHeight);
  return true;
}

bool CWinSystemGbmGLESContext::DestroyWindowSystem()
{
  ReleaseGuiComposite();
  return CWinSystemGbmEGLContext::DestroyWindowSystem();
}
#endif

void CWinSystemGbmGLESContext::ReleaseGuiComposite()
{
  // (after native Dolby Vision output has ended above, which may still set the composite up;
  // left to the destructor, they would be deleted after the context)
  m_guiFbo.Cleanup();
  m_guiFboWidth = 0;
  m_guiFboHeight = 0;
  m_guiFboAttachDepth = false;
  m_compositeShader.reset();
  if (m_guiMask)
  {
    dvbridge_guimask_destroy(m_guiMask);
    m_guiMask = nullptr;
    m_hdrMaskPending = false;
  }
  if (m_coverMask)
  {
    dvbridge_guimask_destroy(m_coverMask);
    m_coverMask = nullptr;
    m_coverPending = false;
    m_coverKnown = false;
  }
  m_guiCompositing = false;
}

bool CWinSystemGbmGLESContext::CreateContext()
{
  const EGLint version = (m_renderableType == EGL_OPENGL_ES3_BIT) ? 3 : 2;

  CEGLAttributesVec contextAttribs;
  contextAttribs.Add({{EGL_CONTEXT_CLIENT_VERSION, version}});

  if (!m_eglContext.CreateContext(contextAttribs))
  {
    CLog::Log(LOGERROR, "EGL context creation failed");
    return false;
  }
  return true;
}

namespace
{
// Hades: a DRM pixel format by its four letters ("XR30")
std::string FourccName(uint32_t format)
{
  std::string name;
  for (int i = 0; i < 4; ++i)
  {
    const char c = static_cast<char>((format >> (8 * i)) & 0xff);
    if (c > ' ' && c < 0x7f)
      name += c;
  }
  return name;
}

// ... and the depth of each of its RGB components, for the formats of a picture that Kodi scans
// out: "8", "10", "16f" (half float); empty for another one
const char* FourccDepth(uint32_t format)
{
  switch (format)
  {
    case DRM_FORMAT_XRGB8888:
    case DRM_FORMAT_ARGB8888:
    case DRM_FORMAT_XBGR8888:
    case DRM_FORMAT_ABGR8888:
      return "8";
    case DRM_FORMAT_XRGB2101010:
    case DRM_FORMAT_ARGB2101010:
    case DRM_FORMAT_XBGR2101010:
    case DRM_FORMAT_ABGR2101010:
      return "10";
    case DRM_FORMAT_XRGB16161616F:
    case DRM_FORMAT_ARGB16161616F:
    case DRM_FORMAT_XBGR16161616F:
    case DRM_FORMAT_ABGR16161616F:
      return "16f";
    default:
      return "";
  }
}

// The primaries and the white point of the mastering display in HDR static metadata (CTA-861.3,
// in units of 0.00002) as one of the standard ones: "p3" (P3 with the D65 white point), "bt2020",
// "bt709"; "other"; empty when the metadata gives none. The order of the three primaries is
// not taken for granted.
std::string MasteringPrimaries(const hdr_metadata_infoframe& m)
{
  bool given = m.white_point.x || m.white_point.y;
  for (const auto& p : m.display_primaries)
    given = given || p.x || p.y;
  if (!given)
    return "";
  const auto near = [](uint16_t value, double reference)
  { return std::abs(value / 50000.0 - reference) <= 0.002; };
  if (!near(m.white_point.x, 0.3127) || !near(m.white_point.y, 0.3290))
    return "other";
  struct Space
  {
    const char* name;
    double xy[3][2];
  };
  static constexpr Space spaces[] = {
      {"p3", {{0.680, 0.320}, {0.265, 0.690}, {0.150, 0.060}}},
      {"bt2020", {{0.708, 0.292}, {0.170, 0.797}, {0.131, 0.046}}},
      {"bt709", {{0.640, 0.330}, {0.300, 0.600}, {0.150, 0.060}}}};
  for (const auto& space : spaces)
  {
    bool all = true;
    for (const auto& reference : space.xy)
    {
      bool found = false;
      for (const auto& p : m.display_primaries)
        found = found || (near(p.x, reference[0]) && near(p.y, reference[1]));
      all = all && found;
    }
    if (all)
      return space.name;
  }
  return "other";
}

// The words in which the player information says the colour of the film (PLAYERINFO::ColourText()):
// Estuary's strings, as $ADDON[skin.estuary n] takes them for its rows in every skin; English
// where there are none
KODI::UTILS::PLAYERINFO::ColourWords ColourWordsOf()
{
  const auto take = [](uint32_t id, std::string& word) { word = EstuaryWord(id, word); };
  KODI::UTILS::PLAYERINFO::ColourWords words;
  take(51834, words.notGiven);
  take(52007, words.assumed);
  take(52008, words.fullRange);
  take(52009, words.limitedRange);
  take(52010, words.linear);
  return words;
}

// The most bits per colour at which NVKMS drives an output, by nvidia-modeset's parameters as
// nvkms_max_output_color_bpc() takes max_output_color_depth (6, 8 or 12; anything else is 10)
// and nvkms-hdmi.c takes hdmi_deepcolor (without it, HDMI stays at 8); 0 when they cannot be
// read. They are read once: they are fixed when the module loads (permission 0444).
int NvidiaOutputDepthLimit(bool hdmi)
{
  static const std::pair<int, bool> parameters = []
  {
    std::string depth;
    std::string deepColour;
    std::ifstream depthFile("/sys/module/nvidia_modeset/parameters/max_output_color_depth");
    std::ifstream deepColourFile("/sys/module/nvidia_modeset/parameters/hdmi_deepcolor");
    if (!(depthFile >> depth) || !(deepColourFile >> deepColour))
      return std::make_pair(0, true);
    const int value = std::atoi(depth.c_str());
    return std::make_pair(value == 6 || value == 8 || value == 12 ? value : 10, deepColour != "N");
  }();
  if (!parameters.first)
    return 0;
  return hdmi && !parameters.second ? std::min(parameters.first, 8) : parameters.first;
}

// A sample rate in kHz: "48", "44.1"
std::string KiloHertz(unsigned int rate)
{
  return rate % 1000 ? StringUtils::Format("{:.1f}", rate / 1000.0) : std::to_string(rate / 1000);
}

// The kind of bitstream that an audio output is sent, as the player information names it
const char* BitstreamName(CAEStreamInfo::DataType type)
{
  switch (type)
  {
    case CAEStreamInfo::STREAM_TYPE_AC3:
      return "ac3";
    case CAEStreamInfo::STREAM_TYPE_EAC3:
      return "eac3";
    case CAEStreamInfo::STREAM_TYPE_TRUEHD:
      return "truehd";
    case CAEStreamInfo::STREAM_TYPE_MLP:
      return "mlp";
    case CAEStreamInfo::STREAM_TYPE_DTS_512:
    case CAEStreamInfo::STREAM_TYPE_DTS_1024:
    case CAEStreamInfo::STREAM_TYPE_DTS_2048:
    case CAEStreamInfo::STREAM_TYPE_DTSHD_CORE:
      return "dts";
    case CAEStreamInfo::STREAM_TYPE_DTSHD:
      return "dtshd";
    case CAEStreamInfo::STREAM_TYPE_DTSHD_MA:
      return "dtshd_ma";
    default:
      return "";
  }
}

// Hades: what a display declares in its EDID, for skins and the system page of the player
// information (hades.tv.*, which the skin says in words; PublishDisplayDeclares()): its HDR
// formats (the EOTFs of its HDR static metadata block, and HDR10+ by its block of any application
// version) and the light it asks for, its Dolby Vision block (the modes it
// offers, its version, its black and its peak, as CDisplayInfo reads it for the decisions), what its HDMI Forum block
// declares (the VRR range, the fastest FRL or TMDS only, ALLM, QMS) and AMD's block of FreeSync; and whether the
// EDID comes from the display or through a sound bar, an AV receiver or a switch, by its HDMI address, with the
// sound formats it declares, since through such a device what is declared above is that device's (EdidHdmiPath.h).
// Nothing without display information (no EDID that could be read): the page says so.
std::map<std::string, std::string> DeclaresOf(const KODI::UTILS::CDisplayInfo* display)
{
  std::map<std::string, std::string> keys;
  if (!display)
    return keys;
  std::vector<std::string> hdr;
  if (display->SupportsEOTF(KODI::UTILS::Eotf::PQ))
    hdr.emplace_back("HDR10");
  if (display->SupportsEOTF(KODI::UTILS::Eotf::HLG))
    hdr.emplace_back("HLG");
  if (display->DeclaresHDR10Plus())
    hdr.emplace_back(display->HDR10PlusVersion() >= 1 ? "HDR10+" : "HDR10+ (v0)");
  keys["hades.tv.hdr"] = hdr.empty() ? "none" : StringUtils::Join(hdr, ", ");
  // (its light, in nits: the desired maximum of its HDR static metadata block, and the black and the peak
  // of its Dolby Vision block; nothing where it gives none. Some displays declare less than they show)
  if (const float peak = display->DesiredContentMaxLuminance(); peak > 0.0f)
    keys["hades.tv.hdrpeak"] = StringUtils::Format("{:.0f}", peak);
  // (Standard with the Dolby vendor InfoFrame, Low-Latency, or only the older signalling of HDMI
  // 1.4b. "unread" covers invalid blocks and interfaces that Hades cannot interpret.)
  const KODI::UTILS::DolbyVideoBlock& dv = display->GetDolbyVideoBlock();
  if (!dv.valid)
    keys["hades.tv.dv"] = display->SupportsDolbyVision() ? "unread" : "none";
  else
  {
    keys["hades.tv.dv"] = dv.ModeUnknown()             ? "unread"
                          : dv.standard && dv.lowLatency ? "stdll"
                          : dv.standard                  ? "std"
                          : dv.lowLatency                ? "ll"
                                                        : "old";
    keys["hades.tv.dvversion"] = std::to_string(dv.version);
    if (dv.targetMaxNits > 0.0)
    {
      keys["hades.tv.dvpeak"] = StringUtils::Format("{:.0f}", dv.targetMaxNits);
      // (the black as short as it can be said: 0, 0.0001, 0.005)
      keys["hades.tv.dvblack"] = StringUtils::Format("{:.4g}", std::round(dv.targetMinNits * 1e4) / 1e4);
    }
  }
  const KODI::UTILS::HdmiForumSink& forum = display->GetHdmiForumSink();
  if (forum.vrrMinHz)
  {
    keys["hades.tv.vrrmin"] = std::to_string(forum.vrrMinHz);
    if (forum.vrrMaxHz)
      keys["hades.tv.vrrmax"] = std::to_string(forum.vrrMaxHz);
  }
  else
    keys["hades.tv.vrrmin"] = "none";
  if (!forum.declared)
    keys["hades.tv.frl"] = "none";
  else if (forum.maxFrlRate)
  {
    keys["hades.tv.frl"] = "frl";
    const auto [lanes, gbps] = ::HOTPLUG_RELINK::FrlLanesAndGbps(forum.maxFrlRate);
    if (lanes)
    {
      keys["hades.tv.frllanes"] = std::to_string(lanes);
      keys["hades.tv.frlgbps"] = std::to_string(gbps);
    }
  }
  else
  {
    keys["hades.tv.frl"] = "tmds";
    if (forum.maxTmdsMhz)
      keys["hades.tv.tmdsmhz"] = std::to_string(forum.maxTmdsMhz);
  }
  // (ALLM, QMS and FreeSync on one row of the page: those declared, "none" without any)
  std::vector<std::string> features;
  if (forum.allm)
    features.emplace_back("ALLM");
  if (forum.qms)
    features.emplace_back("QMS");
  if (display->DeclaresFreeSync())
    features.emplace_back("FreeSync");
  keys["hades.tv.features"] = features.empty() ? "none" : StringUtils::Join(features, ", ");
  // ("direct", "through", or nothing where the address says nothing: an EDID without HDMI VSDB, 0.0.0.0, F.F.F.F)
  const KODI::UTILS::EdidHdmiPath& path = display->GetHdmiPath();
  if (path.Between() >= 0)
  {
    keys["hades.tv.path"] = path.Between() == 0 ? "direct" : "through";
    keys["hades.tv.address"] = path.AddressText();
  }
  const std::string audio = path.AudioText();
  keys["hades.tv.audio"] = audio.empty() ? "none" : audio;
  return keys;
}
} // namespace

// Hades: what the display declares (DeclaresOf()), for every skin and at all times, not only
// while the player information is open: published when Kodi starts, after each hot-plug event and
// each new output (m_displayDeclaresGen), and when the display information is another one (a video
// that found another display, or an EDID that changed: a TV whose settings change it, FreeSync or
// QMS on an LG). Every key is set, empty where it does not apply (all of them without display
// information).
void CWinSystemGbmGLESContext::PublishDisplayDeclares()
{
  static constexpr const char* KEYS[] = {
      "hades.tv.hdr",     "hades.tv.dv",       "hades.tv.dvversion", "hades.tv.vrrmin",
      "hades.tv.vrrmax",  "hades.tv.frl",      "hades.tv.frllanes",  "hades.tv.frlgbps",
      "hades.tv.tmdsmhz", "hades.tv.features", "hades.tv.path",      "hades.tv.address",
      "hades.tv.audio",   "hades.tv.converter", "hades.tv.converterdv", "hades.tv.hdrpeak",
      "hades.tv.dvpeak",  "hades.tv.dvblack"};
  const unsigned int generation = m_displayDeclaresGen.load(std::memory_order_acquire);
  auto display = DeclaredDisplay();
  if (generation == m_declaresPublishedGen && display == m_declaresPublishedDisplay)
    return;
  auto* gui = CServiceBroker::GetGUI();
  CGUIWindow* home = gui ? gui->GetWindowManager().GetWindow(WINDOW_HOME) : nullptr;
  if (!home)
    return;
  std::map<std::string, std::string> keys = DeclaresOf(display.get());
  // (and the converter behind the output: who it is, and what Automatic does with it)
  const auto [converter, converterUse] = DVConverterSeen();
  keys["hades.tv.converter"] = converter;
  keys["hades.tv.converterdv"] = converterUse;
  for (const char* key : KEYS)
  {
    const auto it = keys.find(key);
    home->SetProperty(key, it == keys.end() ? std::string() : it->second);
  }
  m_declaresPublishedGen = generation;
  m_declaresPublishedDisplay = std::move(display);
}

std::function<OUTPUT_SAID::Said()> CWinSystemGbmGLESContext::OutputReading() const
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  const CDRMCrtc* crtc = drm ? drm->GetCrtc() : nullptr;
  if (!connector || !crtc)
    return {};
  const std::string driver = drm->DriverName();
  // (nvidia-drm says it in properties of its own: read on the other thread with a descriptor of its own, as the
  // kernel takes the locks of the output for it)
  if (driver == "nvidia-drm")
  {
    const uint32_t link = connector->GetPropertyId("NV_OUTPUT_LINK");
    const uint32_t bpc = connector->GetPropertyId("NV_OUTPUT_BPC");
    const int own = link ? fcntl(drm->GetFileDescriptor(), F_DUPFD_CLOEXEC, 0) : -1;
    if (own < 0)
      return {};
    const std::shared_ptr<const int> fd(new int(own),
                                        [](const int* opened)
                                        {
                                          close(*opened);
                                          delete opened;
                                        });
    return [fd, id = *connector->GetConnectorId(), link, bpc]
    {
      std::optional<uint64_t> linkSaid, bpcSaid;
      const std::unique_ptr<drmModeObjectProperties, decltype(&drmModeFreeObjectProperties)> all(
          drmModeObjectGetProperties(*fd, id, DRM_MODE_OBJECT_CONNECTOR), &drmModeFreeObjectProperties);
      for (uint32_t i = 0; all && i < all->count_props; ++i)
      {
        if (all->props[i] == link)
          linkSaid = all->prop_values[i];
        else if (bpc && all->props[i] == bpc)
          bpcSaid = all->prop_values[i];
      }
      return OUTPUT_SAID::OfNvidia(linkSaid, bpcSaid);
    };
  }
  struct stat node = {};
  if (fstat(drm->GetFileDescriptor(), &node) != 0 || !S_ISCHR(node.st_mode))
    return {};
  const std::string file = OUTPUT_SAID::FileOf(driver, minor(node.st_rdev), crtc->GetOffset());
  if (file.empty())
    return {};
  return [file, bpcFile = LINK_BPC::FileOf(driver, minor(node.st_rdev), crtc->GetOffset())]
  { return OUTPUT_SAID::Read(file, bpcFile); };
}

OUTPUT_SAID::Said CWinSystemGbmGLESContext::OutputSaid(bool again)
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const CDRMConnector* connector = drm ? drm->GetConnector() : nullptr;
  const CDRMCrtc* crtc = drm ? drm->GetCrtc() : nullptr;
  const drmModeModeInfo* mode = drm ? drm->GetSelectedMode() : nullptr;
  // (a mode that waits for its commit: the output is still the one before)
  if (!connector || !crtc || !mode || !drm->SelectedModeOnOutput())
    return {};
#ifdef HAVE_DVBRIDGE
  const bool transport = m_outputHandover.HoldsOutput();
#else
  const bool transport = false;
#endif
  // Everything that the drivers look at for it: the display (which another EDID makes another one), the mode, the
  // limit of the depth, the HDR signalling with HDR10+, the colorimetry, the colour format, the range and the tunnel
  const auto value = [connector](const char* name)
  { return connector->GetPropertyValue(name).value_or(0); };
  const std::string output = StringUtils::Format(
      "{}/{}/{}: {}x{} {} {}x{} {:x}, {} {}{} {} {} {} {}", *connector->GetConnectorId(), crtc->GetCrtcId(),
      m_displayDeclaresGen.load(std::memory_order_acquire), mode->hdisplay, mode->vdisplay, mode->clock, mode->htotal,
      mode->vtotal, mode->flags, value("max bpc"), static_cast<int>(ReadOutputEotf()), HDR10PlusSent() ? "+" : "",
      value("Colorspace"), value("color format"), value("Broadcast RGB"), transport);
  if (!m_outputReader)
    m_outputReader = std::make_unique<OUTPUT_SAID::CReader>(
        [](std::function<void()> task)
        { CServiceBroker::GetJobManager()->Submit([task = std::move(task)]() { task(); }); });
  const OUTPUT_SAID::Said said = m_outputReader->Of(output, [this] { return OutputReading(); }, again);
  if (said.Known())
  {
    const std::string line = StringUtils::Format("{} in {}x{} at a clock of {} kHz", OUTPUT_SAID::LogText(said),
                                                 mode->hdisplay, mode->vdisplay, mode->clock);
    if (line != m_outputSaidLine)
    {
      m_outputSaidLine = line;
      CLog::Log(LOGINFO, "Output: {}, as {} says", line, drm->DriverName());
    }
  }
  return said;
}

void CWinSystemGbmGLESContext::LogOutputAround(std::chrono::steady_clock::time_point now)
{
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const auto video =
      player && player->IsPlayingVideo() ? std::optional(DVBRIDGE::VideoNumber()) : std::nullopt;
  if (!m_outputMoments)
    m_outputMoments = std::make_unique<OUTPUT_SAID::CMoments>();
  const auto moment = m_outputMoments->Look(video, m_playStatePublished == "ready", now);
  // (before a video: what was read in the menus, for its output may be another one already)
  if (moment == OUTPUT_SAID::Moment::BEFORE && !m_outputSaidInMenus.empty())
    CLog::Log(LOGINFO, "Output before video {}: {}", m_outputMoments->Video(), m_outputSaidInMenus);
  if (!video)
    if (const auto said = OutputSaid(false); said.Known())
      m_outputSaidInMenus = OUTPUT_SAID::LogText(said);
  if (moment == OUTPUT_SAID::Moment::NONE || moment == OUTPUT_SAID::Moment::BEFORE)
    return;
  // (the others: read now, whatever Kodi thinks that it set)
  auto reading = OutputReading();
  if (!reading)
    return;
  std::string asked = CHDROutputRead::Label(ReadOutputEotf());
  bool sdrMenus = !m_hdr10Menus;
#ifdef HAVE_DVBRIDGE
  if (NativeDVOutputInUse())
    asked = "dv";
  sdrMenus = sdrMenus && !m_dvMenus;
#endif
  CServiceBroker::GetJobManager()->Submit(
      [reading = std::move(reading), moment, of = m_outputMoments->Video(), asked, sdrMenus]()
      {
        if (const auto line = OUTPUT_SAID::LineOf(moment, of, reading(), asked, sdrMenus); !line.text.empty())
          CLog::Log(line.warning ? LOGWARNING : LOGINFO, "{}", line.text);
      });
}

//! Hades: the rows of the Video page of what the picture is given besides being drawn as it is: what it has, or why it
//! has not what was asked for; none of what was not, or is not for this video
static void PictureExtrasInfo(const KODI::PICTURE_EXTRAS::Told& told, std::map<std::string, std::string>& info)
{
  using KODI::PICTURE_EXTRAS::BandsWhy;
  using KODI::PICTURE_EXTRAS::Shown;
  const auto text = [](uint32_t id)
  { return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id); };
  const auto state = [&text](Shown shown, const std::string& on) -> std::string
  {
    switch (shown)
    {
      case Shown::NONE:
        return "";
      case Shown::ON:
        return on;
      case Shown::SLOW:
        return text(66533);
      case Shown::FAILED:
        return text(66534);
      case Shown::NATIVE_DV:
        return text(66538);
    }
    return "";
  };
  switch (told.bands)
  {
    case BandsWhy::USE:
      info["hades.video.bands"] = text(66531);
      break;
    case BandsWhy::OUTPUT:
      info["hades.video.bands"] = text(66532);
      break;
    case BandsWhy::SLOW:
      info["hades.video.bands"] = text(66533);
      break;
    case BandsWhy::FAILED:
      info["hades.video.bands"] = text(66534);
      break;
    case BandsWhy::FIELD:
      info["hades.video.bands"] = text(66535);
      break;
    case BandsWhy::OFF:
    case BandsWhy::HDR:
    case BandsWhy::DEPTH:
    case BandsWhy::PLANES:
      break;
  }
  info["hades.video.edges"] = state(told.edges, text(66536));
  info["hades.video.sharpness"] = state(told.sharpened, StringUtils::Format("{:.2f}", told.sharpness));
  info["hades.video.stretch"] = told.stretched ? text(66537) : "";
}

void CWinSystemGbmGLESContext::PlayerInfoOpens()
{
  if (!m_bRenderCreated)
    return;
  // (as PublishDVInfo() runs, without the lock of the graphics: what is asked here of the player and of
  // the audio engine can wait for a thread that wants it)
  CSingleExit exitit(GetGfxContext());
  PublishPlayerInfo(false, true, true);
}

void CWinSystemGbmGLESContext::PublishPlayerInfo(bool summary,
                                                 std::optional<bool> visible,
                                                 bool opens)
{
  auto* gui = CServiceBroker::GetGUI();
  if (!gui)
    return;
  auto& windows = gui->GetWindowManager();
  const bool page = visible ? *visible : PlayerInfoPageVisible(windows);
  const auto now = std::chrono::steady_clock::now();
  // Align details with the output clock. With two independent
  // half-second timers the next metadata update can otherwise leave a reader
  // just one frame to see each complete picture. Keep real time for expiry,
  // statistics and the page on its own.
  auto outputTime = now;
#ifdef HAVE_DVBRIDGE
  if (now - m_dvPublishTime < std::chrono::milliseconds(500))
    outputTime = m_dvPublishTime;
#endif
  const bool checking = PlayerInfoRequested(m_checkRunning, now);
  const KODI::UTILS::PLAYERINFO::Publishing publishing =
      KODI::UTILS::PLAYERINFO::PublishingFor(page, checking);
  // Hades: the values are worked out for the page (or the check), and once for the playback summary
  // (PublishPlaybackSummary()), the page closed or not
  const bool shown = publishing.values || summary;
  if (!summary && !publishing.values && !m_playerInfoShown)
    return;
  // Release the sampler when the page closes even if another reader keeps the details alive.
  if (m_playerInfoPage && !page && m_gpuSensors)
    m_gpuSensors->Release();
  m_playerInfoPage = page;
  const auto tick = checking ? outputTime : now;
  if (!summary && publishing.values && m_playerInfoShown &&
      tick - m_playerInfoTime < std::chrono::milliseconds(500))
    return;
  // Hades: the first publication of the page runs on the thread that presents the frames, as the page
  // opens and before its first frame (PlayerInfoOpens()): it is timed, and said at INFO the first time
  // and wherever it took a refresh or more
  const bool opening = publishing.values && !m_playerInfoShown;
  // (Hades: a pass for the summary alone, the page closed, is not the page's)
  if (publishing.values || !summary)
  {
    m_playerInfoShown = publishing.values;
    m_playerInfoTime = tick;
  }
  CGUIWindow* home = windows.GetWindow(WINDOW_HOME);
  if (!home)
    return;

#ifdef HAVE_DVBRIDGE
  const unsigned int detailsVideo = publishing.values ? DVBRIDGE::VideoNumber() : 0;
#endif
  // Keep the reader record outside the page map. A page alone or a summary
  // should not allocate or look up a key for it.
  std::string readerPicture;
  // Every key is always set, empty when it does not apply or is not known; all of them once the
  // dialog closes.
  std::map<std::string, std::string> info{
      {"hades.out.display", ""},
      {"hades.out.displaykey", ""},
      {"hades.audio.spkobj", ""},
      {"hades.audio.spkdecl", ""},
      {"hades.audio.objects", ""},
      {"hades.audio.decl", ""},
      {"hades.audio.declby", ""},
      {"hades.audio.declwhy", ""},
      {"hades.audio.declmore", ""},
      {"hades.audio.declfrom", ""},
      {"hades.audio.sent", ""},
      {"hades.audio.fold", ""},
      {"hades.audio.folddrop", ""},
      // Hades: what the user set that changes the sound (settings/SoundChanges.h), in one line
      {"hades.audio.changed", ""},
      // Hades: the picture against its sound as they leave this device: together, late or early (the
      // picture), and by how many ms
      {"hades.av.state", ""},
      {"hades.av.offset", ""},
      {"hades.out.connector", ""},
      {"hades.out.driver", ""},
      {"hades.out.mode", ""},
      {"hades.out.stereo", ""},
      {"hades.out.mode3d", ""},
      // Hades: the picture of one eye of a 3D video, in the video and as it goes out
      {"hades.video.eye", ""},
      {"hades.out.eye", ""},
      {"hades.out.stereo3d", ""},
      {"hades.out.stereo3dby", ""},
      {"hades.out.modeplain", ""},
      {"hades.out.signal", ""},
      // Hades: an SDR video that goes out in HDR10 (CSdrAsHdr10): as it was mastered (exact), or its highlights
      // (highlights), and its mid-tones too (midtones), taken up; empty for any other
      {"hades.out.sdrashdr10", m_sdrAsHdr10Shown.load()},
      {"hades.out.colorspace", ""},
      {"hades.out.content", ""},
      {"hades.out.depthkind", ""},
      {"hades.out.depth", ""},
      {"hades.out.plane", ""},
      {"hades.out.linkformat", ""},
      {"hades.out.link", ""},
      {"hades.out.frllanes", ""},
      {"hades.out.frlgbps", ""},
      {"hades.out.tmdsmhz", ""},
      {"hades.out.pixelformat", ""},
      // Hades (3.0): what the driver says that the output sends (OutputSaid.h): its colorimetry and range in words, all
      // of it as kodi.log has it, and one sentence where that is not what was asked for
      {"hades.out.colour", ""},
      {"hades.out.said", ""},
      {"hades.out.differs", ""},
      {"hades.out.vrr", ""},
      {"hades.out.vrrtext", ""},
      {"hades.out.depthwhy", ""},
      {"hades.out.fbformat", ""},
      {"hades.out.fbdepth", ""},
      {"hades.out.mastering", ""},
      {"hades.out.primaries", ""},
      {"hades.out.cll", ""},
      {"hades.audio.path", ""},
      {"hades.audio.format", ""},
      {"hades.audio.channels", ""},
      {"hades.audio.rate", ""},
      {"hades.audio.bits", ""},
      {"hades.audio.srcrate", ""},
      {"hades.audio.srcbits", ""},
      {"hades.audio.why", ""},
      {"hades.audio.bitrate", ""},
      {"hades.video.size", ""},
      {"hades.video.bitrate", ""},
      {"hades.video.avgbitrate", ""},
      {"hades.sys.cpu", ""},
      {"hades.sys.memory", ""},
      {"hades.sys.memorypct", ""},
      {"hades.sys.gpu", ""},
      {"hades.sys.gputemp", ""},
      {"hades.sys.gpuread", ""},
      {"hades.sys.driverversion", ""},
      {"hades.sys.hades", ""},
      {"hades.sys.build", ""},
      {"hades.sys.kernel", ""},
      // (Hades: what the display declares in its EDID, hades.tv.*, is there for every skin at all
      // times, also when this closes: PublishDisplayDeclares())
      // (Hades: HDR10+, the video's and what the display is sent of it)
      {"hades.video.hdr10plus", ""},
      {"hades.out.hdr10plus", ""},
      {"hades.out.hdr10plus.average", ""},
      {"hades.out.hdr10plus.p99", ""},
      {"hades.out.hdr10plus.target", ""},
      {"hades.out.hdr10plus.anchors", ""},
      // Hades: the sentence at the top of the overview page and what the pages need beyond it
      {"hades.sum.state", ""},
      {"hades.sum.code", ""},
      {"hades.sum.arg", ""},
      {"hades.sum.todo", ""},
      {"hades.sum.more", ""},
      {"hades.sum.head", ""},
      {"hades.sum.vbadge", ""},
      {"hades.sum.abadge", ""},
      {"hades.audio.spk", ""},
      {"hades.audio.spkfrom", ""},
      {"hades.video.upscaler", ""},
      {"hades.video.upscalerscope", ""},
      {"hades.video.scaling", ""},
      {"hades.video.tonemap", ""},
      {"hades.video.sdrwhite", ""},
      {"hades.video.sdrgamma", ""},
      {"hades.video.color", ""},
      {"hades.video.colorkind", ""},
      {"hades.video.matrix", ""},
      {"hades.src.mastering", ""},
      {"hades.src.cll", ""},
      // Hades: what can be done about the sentence without leaving the video
      // (utils/PlaybackRemedy.h): its kind, the setting, and the name and value for the button
      {"hades.fix.kind", ""},
      {"hades.fix.setting", ""},
      {"hades.fix.name", ""},
      {"hades.fix.value", ""},
      // Hades: the line over the video (videoscreen.hadesminiline): its corner in words, and "yes"
      // where it went for this video
      {"hades.mini.corner", ""},
      {"hades.mini.gaveway", ""},
      {"hades.play.dropped", ""},
      {"hades.play.skipped", ""},
      {"hades.out.ratefit", ""},
      {"hades.video.area", ""},
      {"hades.video.zoom", ""},
      {"hades.video.projector", ""},
      {"hades.video.lut", ""},
      {"hades.video.byhand", ""},
      {"hades.video.bands", ""},
      {"hades.video.edges", ""},
      {"hades.video.sharpness", ""},
      {"hades.video.stretch", ""},
      {"hades.video.decoding", ""},
      {"hades.video.api", ""},
      // Hades: the settings that change the picture from the film (settings/PictureDefaults.h): their
      // words for the line of the overview page, and their ids for its button
      {"hades.pic.changed", ""},
      {"hades.pic.count", ""},
      {"hades.pic.ids", ""},
      {"hades.pic.profile", ""},
      {"hades.pic.reason", ""}};
  // Hades: ... and what the player saw of the source and of the video since it began
  KODI::UTILS::CPlaybackWatch::Declare(info);
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const bool videoPlaying = shown && player && player->IsPlayingVideo();
  const auto sound = shown && player && (videoPlaying || player->IsPlayingAudio())
                         ? ReadPlayingSound(*player)
                         : PlayingSound{};
  int videoWidth = 0, videoHeight = 0;
  double modeHz = 0.0; // the refresh rate of the mode that is set
  if (shown)
  {
    // The display and the output: the mode that is set, and the properties of the connector as
    // the kernel took them with the last commit that it accepted (CDRMAtomic keeps them then:
    // asking the kernel would take all its mode-setting locks from the thread that draws), with
    // the content of the HDR metadata blob, when there is one
    CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
    const int fd = m_DRM ? m_DRM->GetFileDescriptor() : -1;
#ifdef HAVE_DVBRIDGE
    info["hades.out.display"] = DisplayModel();
    // (Hades: ... and its key, by which Check this setup keeps what it found of HDR in 3D there:
    // KODI::UTILS::STEREO3D::HdrIn3D)
    info["hades.out.displaykey"] = DisplayModeKey();
    // (Hades: HDR over the tunnel is the HDR10 or HLG it carries, not Dolby Vision)
    const bool tunnel = m_dvSignalling && m_outputHandover.HeldHdr10Tunnel();
    const bool native =
        KODI::WINDOWING::GBM::HDR10_TUNNEL::InfoNativeDolbyVision(m_dvSignalling, tunnel);
#else
    const bool native = false;
#endif
    if (fd >= 0 && m_playerInfoDriver.empty())
    {
      if (drmVersionPtr version = drmGetVersion(fd))
      {
        m_playerInfoDriver = version->name ? version->name : "";
        // Hades: and its version, for the system page: that of its DRM interface (amdgpu, i915,
        // xe); nvidia-drm's says nothing of the driver, whose own the module gives
        m_playerInfoDriverVersion =
            StringUtils::Format("{}.{}.{}", version->version_major, version->version_minor,
                                version->version_patchlevel);
        drmFreeVersion(version);
      }
      if (m_playerInfoDriver == "nvidia-drm")
      {
        std::ifstream file("/sys/module/nvidia/version");
        std::string said;
        if (std::getline(file, said) && !StringUtils::Trim(said).empty())
          m_playerInfoDriverVersion = said;
      }
    }
    info["hades.out.driver"] = m_playerInfoDriver;
    info["hades.sys.driverversion"] = m_playerInfoDriverVersion;
    if (const auto* mode = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
        mode && mode->htotal && mode->vtotal)
    {
      // as the kernel takes the refresh rate of a mode (drm_mode_vrefresh()): in fields for an
      // interlaced one
      // (Hades: with VRR following a video at its own rate, the rate of its flips as measured, which
      // the display shows: ShownModeTextOf())
      // (Hades: in frame packing, the raster that the display gets, both eyes and the lines between
      // them: "1920x2205"; and how the 3D output goes, for the skin: StereoShownCode())
      const STEREO::Shown shown3d = StereoOutputShown();
      info["hades.out.mode"] = shown3d == STEREO::Shown::FRAME_PACKING
                                   ? FramePackedModeTextOf(*mode, m_DRM->GetSelectedStereoMode())
                                   : ShownModeTextOf(*mode, *this, &modeHz);
      // (Hades: the rate of a frame-packed mode too, which says whether it fits the video's: a film at 24
      // or 48 pictures a second in a mode at 60 Hz)
      if (shown3d == STEREO::Shown::FRAME_PACKING)
        modeHz = ModeRefreshOf(*mode);
      info["hades.out.stereo"] = StereoShownCode(shown3d);
      info["hades.out.eye"] = KODI::UTILS::PLAYERINFO::EyeOfOutput(info["hades.out.stereo"],
                                                                   mode->hdisplay, mode->vdisplay);
      // (... and the mode again where there is a 3D output, which never goes with VRR: the overview
      // says the mode and the 3D output in one line, HadesOvModeVar)
      info["hades.out.mode3d"] = shown3d == STEREO::Shown::NONE ? "" : info["hades.out.mode"];
      // (Hades: ... and what a 3D video goes out as there, and whether the choice for 3D video made it: NoteStereoVideo())
      info["hades.out.stereo3d"] =
          shown3d == STEREO::Shown::NONE ? "" : m_stereo3dSignal.load(std::memory_order_relaxed);
      info["hades.out.stereo3dby"] =
          info["hades.out.stereo3d"].empty() ? "" : m_stereo3dBy.load(std::memory_order_relaxed);
      // (... and without the mark of VRR for the System page, whose VRR row, just above, says it:
      // the mode row there has no room for both)
      std::string plain = info["hades.out.mode"];
      if (StringUtils::EndsWith(plain, " (VRR)"))
        plain.erase(plain.size() - 6);
      info["hades.out.modeplain"] = plain;
    }
    if (connector && fd >= 0)
    {
      info["hades.out.connector"] = connector->GetName();
      const auto value = [&](const char* name) { return connector->GetPropertyValue(name); };
      // Hades (3.0): what the output sends, as its driver says it (OutputSaid.h); nvidia-drm says it with the link, below
      OUTPUT_SAID::Said said = m_playerInfoDriver == "nvidia-drm" ? OUTPUT_SAID::Said{} : OutputSaid(publishing.values);
      const auto nvidiaBpc = connector->SupportsProperty("NV_OUTPUT_BPC")
                                 ? connector->ReadPropertyValue("NV_OUTPUT_BPC")
                                 : std::nullopt;
      // Hades: the connection to the TV, for the system page. The link that nvidia-drm says
      // (NV_OUTPUT_LINK, HotplugRelink.h): FRL with its lanes and the rate of each, or TMDS with
      // its character rate (TmdsKHz(): the pixel clock of the mode at the depth that the output
      // goes at, NV_OUTPUT_BPC, and in its format); and that format. No other driver says it.
      {
        namespace RELINK = HOTPLUG_RELINK;
        const auto link = connector->SupportsProperty("NV_OUTPUT_LINK")
                              ? connector->ReadPropertyValue("NV_OUTPUT_LINK")
                              : std::nullopt;
        const RELINK::Link kind = RELINK::LinkOf(link);
        if (link)
          said = OUTPUT_SAID::OfNvidia(link, nvidiaBpc);
        info["hades.out.link"] = kind == RELINK::Link::TMDS             ? "tmds"
                                 : kind == RELINK::Link::TMDS_SCRAMBLED ? "tmdsscrambled"
                                 : kind == RELINK::Link::FRL            ? "frl"
                                 : kind == RELINK::Link::DP             ? "dp"
                                                                        : "unknown";
        if (kind == RELINK::Link::FRL)
        {
          const auto [lanes, gbps] = RELINK::FrlLanesAndGbps(RELINK::FrlRateOf(link));
          if (lanes)
          {
            info["hades.out.frllanes"] = std::to_string(lanes);
            info["hades.out.frlgbps"] = std::to_string(gbps);
          }
        }
        const auto* selected = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
        if ((kind == RELINK::Link::TMDS || kind == RELINK::Link::TMDS_SCRAMBLED) && selected &&
            selected->clock)
        {
          const int depth = nvidiaBpc && *nvidiaBpc ? static_cast<int>(*nvidiaBpc) : 8;
          const int64_t khz = RELINK::TmdsKHz(selected->clock, depth, RELINK::FormatOf(link));
          info["hades.out.tmdsmhz"] = std::to_string((khz + 500) / 1000);
        }
        info["hades.out.pixelformat"] = OUTPUT_SAID::PixelFormat(said);
        // VRR: for a video at its own rate, what became of it, measured (VRR_VIDEO::CStartCheck:
        // being checked, the refreshes follow the video, each picture more than once below the
        // display's VRR minimum, the rate is the mode's, or it did not come on); native Dolby
        // Vision, which changes the mode; on where the CRTC is asked for it (VRR_ENABLED); a video
        // in a mode that does not show it evenly on a display with no mode at its rate; held off
        // where nvidia-drm's HDMI VRR is (NV_HDMI_VRR_OFF: by the settings, or for HDR10+,
        // CHdmiVrrOff); else what the display and the driver offer (vrr_capable).
        // VRR_VIDEO::RowValue()
        namespace VRR = KODI::WINDOWING::GBM::VRR_VIDEO;
        const auto* crtc = m_DRM ? m_DRM->GetCrtc() : nullptr;
        VRR::RowFacts facts;
        facts.applied = VrrVideoApplied();
        facts.multiple = VrrVideoMultiple();
        // (the Dolby Vision transport has the output: native output, or HDR10 in its tunnel)
        facts.nativeDV = NativeDVOutputInUse();
        facts.enabled = crtc ? crtc->GetPropertyValue("VRR_ENABLED") : std::nullopt;
        facts.heldOff = value(KODI::WINDOWING::GBM::CHdmiVrrOff::PROPERTY);
        facts.heldBySetting = !KODI::WINDOWING::GBM::CHdmiVrrOff::Allowed(HdmiVrrAllowedBySetting(),
                                                                          VrrVideoInModeSets());
        facts.capable = value("vrr_capable");
        // (VRR did not come on, and the mode the video plays in has no whole multiple of its rate:
        // not "the mode follows the video", but that no mode is at its rate)
        {
          const double refresh = GetGfxContext().GetResInfo().fRefreshRate;
          const double fps = VrrVideoRefusedFps();
          facts.refusedNoMode = fps > 0.0 && refresh > 0.0 && !VRR::WholeMultipleOf(refresh, fps);
        }
        // (a video in a mode that does not show it evenly, on a display without a mode at its rate
        // or twice it: the Samsung Odyssey G60SD, 23.976 fps at 359.999 Hz with VRR off)
        {
          const double fps =
              videoPlaying
                  ? static_cast<double>(CServiceBroker::GetDataCacheCore().GetVideoFps())
                  : 0.0;
          facts.playingNoMode = fps > 0.0 && modeHz > 0.0 && !VRR::WholeMultipleOf(modeHz, fps) &&
                                !VRR::DisplayHasModeFor(DisplayRefreshes(), fps);
        }
        info["hades.out.vrr"] = VRR::RowValue(facts);
        // (Hades: each picture more than once, below the display's VRR minimum, which the row of
        // its VRR range says: how many times, in the words of the page)
        if (info["hades.out.vrr"] == "repeats")
        {
          std::string text = EstuaryWord(54307, "On: each picture {0} times");
          StringUtils::Replace(text, "{0}", std::to_string(facts.multiple));
          info["hades.out.vrrtext"] = text;
        }
      }
      // Hades: the content type that the AVI InfoFrame says (ContentType.h)
      if (const auto content = value(KODI::WINDOWING::GBM::CONTENT_TYPE::PROPERTY))
      {
        namespace CT = KODI::WINDOWING::GBM::CONTENT_TYPE;
        const auto name = connector->GetPropertyEnumName(CT::PROPERTY, *content);
        const auto type = name ? CT::TypeOfName(*name) : std::nullopt;
        if (type)
          info["hades.out.content"] = CT::RowValue(
              CT::AviOf(CT::DriverOf(m_playerInfoDriver), *type, NativeDVOutputInUse()));
      }
      if (const auto colorspace = value("Colorspace"))
        info["hades.out.colorspace"] =
            connector->GetPropertyEnumName("Colorspace", *colorspace).value_or("");
      // The bits per colour on the link. "max bpc" is an upper limit on amdgpu, i915 and xe, which
      // choose the most that the display and the link take up to it, and say in debugfs what they
      // chose (OutputSaid()); where that cannot be read, the limit is what is known. On
      // nvidia-drm (Hades' own property, nvidia-open-kernel-modules-9000) a value below 10 drives
      // the output at exactly 8 bpc, and 10 or more leaves it to NVKMS, at most nvidia-modeset's
      // max_output_color_depth (10 unless set; 8 on HDMI without hdmi_deepcolor).
      const auto bpc = value("max bpc");
      if (m_playerInfoDriver == "nvidia-drm")
      {
        if (bpc && *bpc < 10)
        {
          info["hades.out.depthkind"] = "fixed";
          info["hades.out.depth"] = "8";
        }
        // Hades: the depth NVKMS drives the output at, where nvidia-drm says it
        // (NV_OUTPUT_BPC, nvidia-open-kernel-modules-9013)
        else if (nvidiaBpc && *nvidiaBpc)
        {
          info["hades.out.depthkind"] = "reported";
          info["hades.out.depth"] = std::to_string(*nvidiaBpc);
        }
        else if (const int most = NvidiaOutputDepthLimit(connector->GetType() == "HDMI-A"))
        {
          info["hades.out.depthkind"] = "upto";
          info["hades.out.depth"] = std::to_string(most);
        }
        else
          info["hades.out.depthkind"] = "driver";
      }
      else if (const unsigned int depth = said.link.bpc)
      {
        info["hades.out.depthkind"] = "reported";
        info["hades.out.depth"] = std::to_string(depth);
      }
      else if (bpc)
      {
        info["hades.out.depthkind"] = "upto";
        info["hades.out.depth"] = std::to_string(*bpc);
      }
      OUTPUT_SAID::Asked asked;
#ifdef HAVE_DVBRIDGE
      // Hades: ... except for HDR output where i915 and amdgpu said what the link carries
      // (ProbeOutputDepth(), with the HDR10 depth guard and DVBRIDGE_LINK_FORMAT): exactly that
      if (!native)
      {
        DVBRIDGE::LINK::Format link;
        {
          std::unique_lock lock(m_outLinkLock);
          link = m_outLink;
        }
        if (link.Known())
        {
          info["hades.out.depthkind"] = "link";
          info["hades.out.depth"] = std::to_string(link.bpc);
          info["hades.out.linkformat"] = DVBRIDGE::LINK::DisplayName(link.format);
          if (link.bpc < 10)
            info["hades.out.depthwhy"] = HDRShallowWhy();
        }
        asked.link = link;
      }
      // Hades (3.0): ... and where the driver says the format and the bits that go out now, those, in SDR too
      if (said.link.Known())
      {
        info["hades.out.depthkind"] = "link";
        info["hades.out.depth"] = std::to_string(said.link.bpc);
        info["hades.out.linkformat"] = DVBRIDGE::LINK::DisplayName(said.link.format);
        if (said.link.bpc >= 10)
          info["hades.out.depthwhy"] = "";
      }
      // Hades: native Dolby Vision goes over HDMI as 8-bit RGB on every driver (the transport, the
      // row above it: nvidia-drm with "max bpc" 8, i915 and amdgpu at the depth the tunnel sets),
      // and its 12-bit picture travels in those 8 bits: the depth says so, not "8 bits (fixed)" or
      // "up to", which read as a limit to raise (a user asked how to get 12 bits)
      if (native)
      {
        info["hades.out.depthkind"] = "dv";
        info["hades.out.depth"] = "8";
        info["hades.out.linkformat"] = "";
        info["hades.out.depthwhy"] = "";
      }
      // Hades: HDR over the tunnel: the display takes YCbCr 4:2:2 at 12 bits, as the AVI
      // InfoFrame of the tunnel tells it; not what the ordinary output was found to send before
      if (tunnel)
      {
        namespace T = KODI::WINDOWING::GBM::HDR10_TUNNEL;
        info["hades.out.depthkind"] = "link";
        info["hades.out.depth"] = std::to_string(T::LINK_DEPTH);
        info["hades.out.linkformat"] = DVBRIDGE::LINK::DisplayName(T::LINK_FORMAT);
        info["hades.out.depthwhy"] = "";
      }
#endif
      // What the display is told of the picture: native Dolby Vision, or the EOTF of the HDR
      // static metadata InfoFrame that the driver has, with its mastering display and light
      // levels; no such metadata: SDR. Hades: a connector without that property cannot send that
      // InfoFrame at all (the HDMI port of Intel graphics of display version 9 without
      // i915.hdmi_hdr_gmp, virtio-gpu): SDR as well, as the projector is told below
      // (PROJECTOR::FeedSignal())
      if (native)
        info["hades.out.signal"] = "dv";
      if (const auto hdr = value("HDR_OUTPUT_METADATA"))
      {
        // A nonzero blob can be unreadable. Only an empty property implies SDR before parsing.
        if (!native && *hdr == 0)
          info["hades.out.signal"] = "sdr";
        std::unique_ptr<drmModePropertyBlobRes, decltype(&drmModeFreePropertyBlob)> blob(
            *hdr ? drmModeGetPropertyBlob(fd, static_cast<uint32_t>(*hdr)) : nullptr,
            &drmModeFreePropertyBlob);
        hdr_output_metadata metadata{};
        if (blob && blob->data && blob->length >= sizeof(metadata))
        {
          std::memcpy(&metadata, blob->data, sizeof(metadata));
          // (metadata type 0: HDMI static metadata type 1, the only one there is)
          if (metadata.metadata_type == 0)
          {
            const auto& frame = metadata.hdmi_metadata_type1;
            if (!native)
            {
              switch (frame.eotf)
              {
                case 0:
                  info["hades.out.signal"] = "sdr";
                  break;
                case 1:
                  info["hades.out.signal"] = "hdrgamma";
                  break;
                case 2:
                  info["hades.out.signal"] = "pq";
                  break;
                case 3:
                  info["hades.out.signal"] = "hlg";
                  break;
                default:
                  info["hades.out.signal"] = "";
                  break;
              }
            }
            // max in cd/m2, min in 0.0001 cd/m2; 0 is "not given" (CTA-861.3). Said least / most, as the
            // film's (hades.src.mastering) and the source display of Dolby Vision are
            if (frame.max_display_mastering_luminance)
              info["hades.out.mastering"] = StringUtils::Format(
                  "{:.4f} / {}", frame.min_display_mastering_luminance / 10000.0,
                  frame.max_display_mastering_luminance);
            info["hades.out.primaries"] = MasteringPrimaries(frame);
            info["hades.out.cll"] = KODI::UTILS::PLAYERINFO::LightLevelsText(
                frame.max_cll, frame.max_fall, EstuaryWord(51834, "not given"));
          }
        }
      }
      else if (!native)
        info["hades.out.signal"] = "sdr";
      // Hades: HDR10+ (SetHDR10Plus()). The video is HDR10+ while its frames carry its metadata
      // (VideoPlayer.HdrType is the stream's, from the demuxer, which says HDR10); the display is
      // sent it while the kernel keeps a payload of it with PQ signalled, and the page shows that
      // payload: the values of the last one sent, as the InfoFrame codes them.
      if (!native && HDR10PlusInVideo())
        info["hades.video.hdr10plus"] = "yes";
      if (const auto sent = native ? std::optional<std::array<uint8_t, 27>>{} : HDR10PlusSent();
          sent && info["hades.out.signal"] == "pq")
      {
        const auto shown = KODI::UTILS::HDR10PLUS::Describe(*sent);
        info["hades.out.signal"] = "hdr10plus";
        info["hades.out.hdr10plus"] = "yes";
        info["hades.out.hdr10plus.average"] = std::to_string(shown.average);
        info["hades.out.hdr10plus.p99"] = std::to_string(shown.p99);
        info["hades.out.hdr10plus.target"] = shown.target >= 992 ? std::string("976+")
                                                                 : std::to_string(shown.target);
        info["hades.out.hdr10plus.anchors"] = std::to_string(shown.anchors);
      }
      // Hades (3.0): the colorimetry and the range that the driver says; an InfoFrame that names no colorimetry leaves
      // it to the mode (CTA-861: BT.709 for HD, BT.601 below), and that is what it is called. In the tunnel both are
      // of the RGB that carries it, not of the picture.
      {
        const auto* selected = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
        const std::string byMode = selected && selected->vdisplay < 720 ? "BT.601" : "BT.709";
#ifdef HAVE_DVBRIDGE
        const bool ordinary = !native && !tunnel;
#else
        const bool ordinary = true;
#endif
        if (ordinary && !said.colorimetry.empty())
        {
          std::string& colour = info["hades.out.colour"];
          colour = OUTPUT_SAID::ColorimetryName(said.colorimetry, byMode);
          // (a driver that does not say the range is not taken to send the limited one)
          if (!said.range.empty())
            colour += ", " + (said.range == "full" ? EstuaryWord(52008, "full range")
                                                   : EstuaryWord(52009, "limited range"));
        }
        info["hades.out.said"] = OUTPUT_SAID::LogText(said);
        // ... and where it is not what was asked for, and stays so: what it is, and what is sent as the signal
        if (publishing.values)
        {
          asked.signal = info["hades.out.signal"];
          if (ordinary)
            asked.colorspace = info["hades.out.colorspace"];
          else
            asked.link = {};
          const auto differs = OUTPUT_SAID::Compare(said, asked, byMode);
          std::string text;
          if (differs)
          {
            text = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(66170);
            StringUtils::Replace(text, "{0}", differs->said);
            StringUtils::Replace(text, "{1}", differs->asked);
          }
          if (!m_outputDiffers)
            m_outputDiffers = std::make_unique<OUTPUT_SAID::CHold>();
          if (m_outputDiffers->Holds(text, now))
          {
            info["hades.out.differs"] = text;
            if (differs->signal)
              info["hades.out.signal"] = said.signal;
          }
        }
      }
    }
    // The picture that is scanned out: the window's framebuffer, unless a renderer has the
    // video on a plane of its own
    if (GetVideoLayerBridge())
      info["hades.out.plane"] = "video";
    else if (const CDRMPlane* plane = m_DRM ? m_DRM->GetGuiPlane() : nullptr)
    {
      info["hades.out.fbformat"] = FourccName(plane->GetFormat());
      info["hades.out.fbdepth"] = FourccDepth(plane->GetFormat());
    }

    // The audio output: what the audio engine's sink was opened with. A bitstream (passthrough,
    // or Kodi's own AC-3 encoding) has its kind in it; PCM has none.
    {
      const auto& sink = sound.sink;
      if (sound.missing)
        info["hades.audio.path"] = "none";
      else if (sound.ready)
      {
        info["hades.audio.channels"] = std::to_string(sink.m_channelLayout.Count());
        info["hades.audio.rate"] = KiloHertz(sink.m_sampleRate);
        if (sink.m_streamInfo.m_type != CAEStreamInfo::STREAM_TYPE_NULL)
        {
          info["hades.audio.path"] = "bitstream";
          info["hades.audio.format"] = BitstreamName(sink.m_streamInfo.m_type);
        }
        else
        {
          info["hades.audio.path"] = "pcm";
          // (Hades: "Sync playback to display" keeps it from passing through: as Kodi does it)
          if (sound.syncToDisplay)
            info["hades.audio.why"] = "syncdisplay";
          info["hades.audio.bits"] =
              sink.m_dataFormat == AE_FMT_FLOAT || sink.m_dataFormat == AE_FMT_DOUBLE ||
                      sink.m_dataFormat == AE_FMT_FLOATP || sink.m_dataFormat == AE_FMT_DOUBLEP
                  ? "float"
                  : std::to_string(CAEUtil::DataFormatToUsedBits(sink.m_dataFormat));
        }
      }
    }

    // The numbers of the stream as Kodi's player information computes them (same source, same
    // units: Kb/s of 1024 bits, Mb/s of 1048576), without the thousands separator that
    // StringUtils::FormatNumber() puts in by the region: next to the decimals of the page,
    // which Kodi writes with a point in every language ({:.3f} of Player.Process(videofps)), a
    // "5.421" or "5,421" could be read as a decimal. No number on the page has one.
    auto& cache = CServiceBroker::GetDataCacheCore();
    videoWidth = cache.GetVideoWidth();
    videoHeight = cache.GetVideoHeight();
    if (videoWidth > 0 && videoHeight > 0)
      info["hades.video.size"] = StringUtils::Format("{}x{}", videoWidth, videoHeight);
    if (const auto [eyeWidth, eyeHeight] = cache.GetVideoEyeSize();
        videoPlaying && eyeWidth > 0 && eyeHeight > 0)
      info["hades.video.eye"] = StringUtils::Format("{}x{}", eyeWidth, eyeHeight);
    if (const int rate = sound.rate; rate > 0)
      info["hades.audio.srcrate"] = KiloHertz(static_cast<unsigned>(rate));
    if (const int bits = sound.bits; bits > 0)
      info["hades.audio.srcbits"] = std::to_string(bits);
    if (const int bitrate = sound.bitrate; bitrate > 0)
      info["hades.audio.bitrate"] = std::to_string(bitrate / 1000); // kb/s, as Kodi's own
    if (const int bitrate = cache.GetVideoLiveBitRate(); bitrate > 0)
      info["hades.video.bitrate"] = StringUtils::Format("{:.1f}", bitrate / 1000000.0); // Mb/s
    // Hades: ... and the average of the whole file, where it is known (FileBitRate())
    if (const int64_t bitrate = cache.GetFileBitRate(); bitrate > 0)
      info["hades.video.avgbitrate"] = StringUtils::Format("{:.1f}", bitrate / 1000000.0); // Mb/s

    // Hades: the versions, for the system page, read once: Hades' own (BUILDER_NAME and
    // BUILDER_VERSION of /etc/os-release, which the image writes; the name only where it is not
    // Hades), the build (its VERSION) and the kernel (uname)
    static const std::array<std::string, 3> versions = []
    {
      std::map<std::string, std::string> os;
      std::ifstream file("/etc/os-release");
      for (std::string line; std::getline(file, line);)
      {
        const size_t equals = line.find('=');
        if (equals == std::string::npos)
          continue;
        std::string text = line.substr(equals + 1);
        if (text.size() >= 2 && text.front() == '"' && text.back() == '"')
          text = text.substr(1, text.size() - 2);
        os[line.substr(0, equals)] = text;
      }
      std::string hades = os["BUILDER_VERSION"];
      if (!os["BUILDER_NAME"].empty() && os["BUILDER_NAME"] != "Hades")
        hades = os["BUILDER_NAME"] + (hades.empty() ? "" : " " + hades);
      std::string kernel = CSysInfo::GetKernelName(true) + " " + CSysInfo::GetKernelVersionFull();
      return std::array<std::string, 3>{hades, os["VERSION"], StringUtils::Trim(kernel)};
    }();
    info["hades.sys.hades"] = versions[0];
    info["hades.sys.build"] = versions[1];
    info["hades.sys.kernel"] = versions[2];

    // The use of all processors, as System.CpuUsage gives it on other systems (on Linux it
    // gives each processor); the memory in use and in all, in MB as System.Memory() has them
    if (const auto cpu = CServiceBroker::GetCPUInfo(); cpu && cpu->SupportsCPUUsage())
      info["hades.sys.cpu"] = std::to_string(cpu->GetUsedPercentage());
    KODI::MEMORY::MemoryStatus memory{};
    KODI::MEMORY::GetMemoryStatus(&memory);
    if (memory.totalPhys)
    {
      info["hades.sys.memory"] = StringUtils::Format(
          "{} / {}", static_cast<unsigned int>((memory.totalPhys - memory.availPhys) / MB),
          static_cast<unsigned int>(memory.totalPhys / MB));
      // the share in use, rounded as System.Memory(used.percent) rounds it. The page shows this
      // property and not that label: the label reads and parses /proc/meminfo each time it is
      // drawn, that is, on every frame while the page is open, for a number that moves slowly.
      info["hades.sys.memorypct"] = StringUtils::Format(
          "{}", static_cast<int>(100.0f * (memory.totalPhys - memory.availPhys) / memory.totalPhys +
                                 0.5f));
    }

    // The use and the temperature of the GPU that draws, as its driver gives them (GPUSENSORS):
    // read by a thread of their own, which this one asks and never waits for; what is shown is
    // its last whole reading, so up to a reading (500 ms) old. hades.sys.gpuread once there is
    // one; a value that the driver does not give stays empty. The temperature in the unit of the
    // region, as System.CPUTemperature has it.
    struct stat node{};
    if (publishing.gpuReadings && fd >= 0 && fstat(fd, &node) == 0 && S_ISCHR(node.st_mode))
    {
      if (!m_gpuSensors)
        m_gpuSensors = std::make_unique<GPUSENSORS::CSampler>(GPUSENSORS::CSampler::Options{});
      m_gpuSensors->Request(node.st_rdev);
      const GPUSENSORS::Reading reading = m_gpuSensors->Last(node.st_rdev);
      if (reading.read)
      {
        info["hades.sys.gpuread"] = "yes";
        if (reading.busy)
          info["hades.sys.gpu"] = std::to_string(*reading.busy);
        if (reading.celsius)
          info["hades.sys.gputemp"] =
              g_langInfo.GetTemperatureAsString(CTemperature::CreateFromCelsius(*reading.celsius));
        if (reading.how != m_gpuSensorsHow)
        {
          m_gpuSensorsHow = reading.how;
          CLog::Log(LOGINFO, "Player information: {}", reading.how);
        }
      }
    }
  }
  // Hades: HDR10 adapted to the display (videoscreen.hadeshdr10adapt): whether it is, and why not
  // where that says something; "no" also where it was decided and no picture was drawn so in the
  // last second (a renderer that cannot, or a failure: kodi.log says which)
  info["hades.out.adapt"] = "";
  info["hades.out.adaptpeaks"] = "";
  if (const HDR10_ADAPT::CState::Snapshot adapt = m_hdr10Adapt.Read(); adapt.ready)
  {
    const char* code = HDR10_ADAPT::Code(adapt.decision.verdict, adapt.mode);
    const int64_t nowNs =
        std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
    if (adapt.decision.verdict == HDR10_ADAPT::Verdict::ADAPTED &&
        nowNs - m_hdr10AdaptShownNs.load(std::memory_order_relaxed) > 1000000000)
      code = "no";
    info["hades.out.adapt"] = code;
    if (*code && adapt.decision.sourcePeak > 0 && HDR10_ADAPT::Usable(adapt.decision.displayPeak))
      info["hades.out.adaptpeaks"] = StringUtils::Format(
          "{:.0f} > {:.0f}", adapt.decision.sourcePeak, adapt.decision.displayPeak);
  }
  // Hades: the sound that plays, of a video or of music alone: the speakers that its layout lights (the
  // bed of an object-based stream says what is lit, not the channels of its core), what the user set that
  // changes it, and why it is decoded
  if (shown && player && (videoPlaying || player->IsPlayingAudio()))
  {
    using namespace KODI::UTILS::PLAYERINFO;
    const auto& presentation = sound.presentation;
    const std::string bed = presentation.objects ? presentation.bedName : "";
    const auto& channels = sound.channels;
    const auto& audio = sound.track;
    // (Hades: where what the player said names no speaker, the usual layout of the stream's number
    // of channels, and the page says that it is that: SpeakersOrUsual())
    const SpeakersShown speakers = SpeakersOrUsual(channels, bed, audio.channels);
    // (Hades: ... with what Hades sends, what the display or receiver declares and the objects it
    // renders, and what a downmix folds: SpeakerPlan.h)
    SpeakerPlanInfo(info, speakers.lit, channels, audio.codecName, sound.ready);
    info["hades.audio.spkfrom"] = speakers.fromCount ? "count" : "";
    info["hades.audio.changed"] = SoundChangedLine(sound, *player);
    // ... and kodi.log says what the player said, once a video, where that named no speaker for 3 s
    // of the page open with a stream of sound playing
    if (videoPlaying && publishing.values && Speakers(channels, bed).empty() && sound.ready)
    {
      const unsigned int video = DVBRIDGE::VideoNumber();
      if (m_speakersUnknownVideo != video)
      {
        m_speakersUnknownVideo = video;
        m_speakersUnknownSaid = false;
        m_speakersUnknownSince = {};
      }
      if (m_speakersUnknownSince == std::chrono::steady_clock::time_point{})
        m_speakersUnknownSince = now;
      else if (!m_speakersUnknownSaid && now - m_speakersUnknownSince >= std::chrono::seconds(3))
      {
        m_speakersUnknownSaid = true;
        CLog::Log(LOGINFO,
                  "Player information: what the player said of the sound names no speaker: its "
                  "layout \"{}\", the bed \"{}\", the stream {} with {} channel(s), {} kb/s; {}",
                  channels, bed, audio.codecName, audio.channels, audio.bitrate / 1000,
                  speakers.fromCount ? "the plane shows the usual layout of that number of "
                                       "channels, and says that it is that"
                                     : "the plane says that the speakers are not known");
      }
    }
    else
      m_speakersUnknownSince = {};
    // decoded to PCM where the settings are why (passthrough off, or off for this format): the sync
    // to the display is told where the sink is opened
    if (info["hades.audio.path"] == "pcm" && info["hades.audio.why"].empty())
    {
      const auto component = CServiceBroker::GetSettingsComponent();
      const auto settings = component ? component->GetSettings() : nullptr;
      if (settings)
        info["hades.audio.why"] = PassthroughOffWhy(
            audio.codecName, settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH),
            settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_AC3PASSTHROUGH),
            settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_EAC3PASSTHROUGH),
            settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_DTSPASSTHROUGH),
            settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_TRUEHDPASSTHROUGH),
            settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_DTSHDPASSTHROUGH));
    }
  }
  // Hades: what the overview page says, decided here (the skins draw it): the sentence, the badges
  // of the formats, the colour of the picture, the pictures dropped and skipped, and whether the rate
  // of the display fits the video's. Nothing of it while the page is not open.
  if (videoPlaying)
  {
    using namespace KODI::UTILS::PLAYERINFO;
    auto& cache = CServiceBroker::GetDataCacheCore();
    const auto dv = [this](const char* key) {
      const auto it = m_dvPublished.find(key);
      return it == m_dvPublished.end() ? std::string() : it->second;
    };
    // the decoder: on the graphics card (hw) or on the processor (sw), and the interface that names it
    if (!cache.GetVideoDecoderName().empty())
    {
      const bool hardware = cache.IsVideoHwDecoder();
      // (Hades: the base view of MV-HEVC by the card, the second by the processor: both)
      const bool mixed = DecoderMixed(cache.GetVideoDecoderName());
      info["hades.video.decoding"] = mixed ? "mixed" : hardware ? "hw" : "sw";
      if (hardware || mixed)
        info["hades.video.api"] = DecoderApi(cache.GetVideoDecoderName());
    }
    info["hades.play.dropped"] = std::to_string(cache.GetVideoDropped());
    info["hades.play.skipped"] = std::to_string(cache.GetVideoSkipped());
    const SourceColour source = GetSourceColour();
    // (Hades: its colour in the words of the page, ColourWordsOf(); of a Dolby Vision stream whose
    // base layer is no picture by itself, the IPT-PQ-c2 its pictures are coded in: FilmColourOf(),
    // from its configuration record)
    const std::string colour = source.known
                                   ? ColourText(source.primaries, source.transfer, source.fullRange,
                                                source.primariesAssumed, ColourWordsOf())
                                   : std::string();
    const FilmColour film =
        FilmColourOf(colour, source.matrix,
                     DVBRIDGE::BaseLayerIsNoPicture(g_dvStreamProfile, g_dvStreamCompatibility));
    info["hades.video.color"] = film.colour;
    info["hades.video.colorkind"] = film.kind;
    info["hades.video.matrix"] = film.matrix;
    info["hades.src.mastering"] = source.mastering;
    if (source.maxCll >= 0)
      info["hades.src.cll"] = LightLevelsText(static_cast<unsigned int>(source.maxCll),
                                              static_cast<unsigned int>(source.maxFall),
                                              EstuaryWord(51834, "not given"));
    const double videoFps = cache.GetVideoFps();
    info["hades.out.ratefit"] = FitRate(modeHz, videoFps);
    // the part of the picture that is not bars, where the RPU says (its level 5: hades.dv.l5 is
    // "left / right / top / bottom" as the RPU gives them). Hades: read as the serializer and the
    // zoom read them (dvbridge_l5_offsets_area()): as offsets of the picture, or of a 3840x2160
    // master it was scaled or cropped from, and as measured for the video (CDVBridgeGLES::L5OfPicture());
    // as offsets of the picture alone, an HD encode that kept the RPU of its master was said to
    // have twice its bars
    {
      int width = 0, height = 0;
      unsigned int offsets[4] = {};
      int area[4] = {};
      if (std::sscanf(info["hades.video.size"].c_str(), "%dx%d", &width, &height) == 2 &&
          std::sscanf(dv("hades.dv.l5").c_str(), "%u / %u / %u / %u", &offsets[0], &offsets[1],
                      &offsets[2], &offsets[3]) == 4 &&
          !dvbridge_l5_offsets_area(width, height, offsets,
                                    CDVBridgeGLES::L5OfPicture(DVBRIDGE::VideoNumber()), area))
        info["hades.video.area"] =
            PictureArea(width, height, area[0], width - area[2], area[1], height - area[3]);
    }
    // Hades: the zoom to the active area, what it does now or why it does nothing
    info["hades.video.zoom"] = ActiveAreaZoomText(m_dvFit);
    // Hades: the control of a projector over the network, while it is on: what it selected, or what
    // stands in the way (network/ProjectorControl.h)
    info["hades.video.projector"] = PROJECTOR::PlayerInfoText();
#ifdef HAVE_DVBRIDGE
    // Hades: the 3D LUT of the display: its file where it is applied, or why it is not (DisplayLut.h)
    info["hades.video.lut"] = LutLine();
    // Hades (3.0): and the rest of what corrects it, set by hand (PictureByHand.h)
    info["hades.video.byhand"] = HandLine();
    // Hades: what the picture is given besides being drawn as it is, or why not where it was asked for (PictureExtras.h)
    PictureExtrasInfo(m_pictureTold, info);
#endif
    // Hades: (Atmos passed through to the receiver, which renders its objects, or decoded here,
    // which leaves them out: AudioBadge())
    const auto& audio = sound.track;
    if (sound.ready)
      info["hades.sum.abadge"] =
          AudioBadge(audio.codecName, sound.presentation.objects ? sound.presentation.bedName : "",
                     audio.channels, info["hades.audio.path"] == "pcm");
    // Hades: ... and how the picture and its sound leave this device, one against the other, without what
    // the user's own settings of it move (CPresentLag)
    if (const auto offset = AvOffsetMs(); offset && sound.ready)
    {
      info["hades.av.offset"] = StringUtils::Format("{:.0f}", std::abs(*offset));
      info["hades.av.state"] = std::abs(*offset) <= AV_TOGETHER_MS ? "together"
                               : *offset > 0                        ? "late"
                                                                    : "early";
    }
#ifdef HAVE_DVBRIDGE
    // Hades: the upscaler of the videos of this one's kind, a setting for all of them, and which
    // kind (the button of the Video page and OK on its tab: PlayerControl(HadesUpscaler))
    info["hades.video.upscaler"] = CGUIDialogVideoSettings::UpscalerChoiceName();
    info["hades.video.upscalerscope"] = CGUIDialogVideoSettings::UpscalerScopeName();
    PictureProcessing processing;
    if (publishing.values)
      VideoProcessing(info, processing);
#endif
    // the picture: its badge, from what the stream is, its Dolby Vision record and its layers
    const std::string hdrType = dv("hades.src.hdrtype");
    int profile = 0, level = 0, compat = 0;
    std::sscanf(dv("hades.src.dv").c_str(), "%d %d %d", &profile, &level, &compat);
    if (!hdrType.empty())
      info["hades.sum.vbadge"] = VideoBadge(hdrType, info["hades.video.hdr10plus"] == "yes",
                                            profile, compat, dv("hades.dv.layers"));
    SummaryInput input;
    input.video = true;
    input.source = hdrType;
    input.dvState = dv("hades.dv.state");
    input.dvReason = dv("hades.dv.reason");
    input.signal = info["hades.out.signal"];
    input.hdrNotSent = HdrNotSentCode();
    // (Hades: where the connector has no HDR property and names the kernel option that gives it one)
    input.hdrGmpOffered = OffersBootOption(CSettings::SETTING_VIDEOSCREEN_HADESHDRGMP);
    // (Hades: an HDR video sent as SDR because the user chose so: HdrAsSdr())
    input.hdrAsSdr = HdrAsSdrApplied();
    input.hdr10Adapted = info["hades.out.adapt"] == "always" || info["hades.out.adapt"] == "brighter";
    input.failed = std::atoi(dv("hades.dv.notshown").c_str());
    input.failedBefore = input.failed > 0 ? static_cast<int>(m_dvLastWindow.notShownBefore) : 0;
    // Hades: the frames that Kodi lost in steady playback, sustained (WatchPlayback() counts them).
    // With the passes of the page (or the check), not those of the playback summary alone; and those of
    // this video, which another that has just begun may not have been told from yet
    if (publishing.values && m_lostFramesVideo == DVBRIDGE::VideoNumber())
    {
      const CLostFrames::Lost lost =
          m_lostFrames.Window(std::chrono::duration<double>(now.time_since_epoch()).count());
      input.dropped = lost.dropped;
      input.skipped = lost.skipped;
      input.lostSustained = lost.sustained;
      input.bufferingLost = lost.bufferingSustained;
      if (const std::string gpu = info["hades.sys.gpu"]; !gpu.empty())
        input.gpuBusy = std::atoi(gpu.c_str());
    }
    input.stepLevel = std::atoi(dv("hades.dv.step").c_str());
    input.felGap = dv("hades.dv.layers") == "FELGAP";
    input.rateFit = info["hades.out.ratefit"];
    {
      const auto component = CServiceBroker::GetSettingsComponent();
      const auto settings = component ? component->GetSettings() : nullptr;
      input.rateFollows = settings && settings->GetInt(CSettings::SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE) !=
                                          ADJUST_REFRESHRATE_OFF;
    }
    input.audioWhy = info["hades.audio.why"];
    input.secondView = CServiceBroker::GetDataCacheCore().GetVideoSecondView();
    // Hades: why an HDR10+ video did not go out as Dolby Vision (DVBRIDGE::Hdr10PlusAsDolbyVision(),
    // decided once a video)
    input.hdr10PlusAsDv = DVBRIDGE::Hdr10PlusAsDolbyVisionWhyNow();
    // ... and what sent it as Dolby Vision to a display that takes HDR10+ (1.2.3: "Always")
    input.hdr10PlusOver = DVBRIDGE::Hdr10PlusAsDolbyVisionOverNow();
    // Hades: ... why it goes out as HDR10, and what would carry the data of its scenes all the same:
    // Dolby Vision, where this display is sent it, or HDR10+ over DisplayPort, where it can be tried
    if (input.source == "hdr10plus" && input.signal == "pq")
      input.hdr10PlusNotSent = HDR10PlusNotSentWhy();
    if (!input.hdr10PlusNotSent.empty())
    {
      input.dvReachable = NativeDVOutputReachable();
      input.hdr10PlusDpOffered = SupportsHdr10PlusDpChoice();
    }
#ifdef HAVE_DVBRIDGE
    // Hades: less arrives from the source than the video takes, and not all of it is here
    input.sourceShort =
        KODI::UTILS::CPlaybackWatch::Get().Meter().Now() == KODI::UTILS::CONNECTION::State::SHORT;
#endif
    const Summary summary = Decide(input);
#ifdef HAVE_DVBRIDGE
    if (publishing.values)
    {
      KODI::UTILS::CPlaybackWatch::Get().Publish(info);
      const auto component = CServiceBroker::GetSettingsComponent();
      const auto settings = component ? component->GetSettings() : nullptr;
      const auto remedy = KODI::UTILS::REMEDY::For(summary.code, summary.arg, summary.todo,
                                                   audio.codecName, processing.method != 0);
      if (const auto labels = CHadesPanelActions::LabelsOf(remedy); !labels.name.empty())
      {
        using KODI::UTILS::REMEDY::Kind;
        info["hades.fix.kind"] = remedy.kind == Kind::SETTING  ? "setting"
                                 : remedy.kind == Kind::OUTPUT ? "output"
                                                               : "upscaler";
        info["hades.fix.setting"] = remedy.setting;
        info["hades.fix.name"] = labels.name;
        info["hades.fix.value"] = labels.value;
      }
      constexpr std::array<uint32_t, 5> CORNERS{351, 66130, 66131, 66132, 66133};
      const int corner =
          settings ? settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESMINILINE) : 0;
      info["hades.mini.corner"] = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
          CORNERS[std::clamp(corner, 0, 4)]);
      info["hades.mini.gaveway"] = CGUIDialogHadesMiniInfo::GaveWay() ? "yes" : "";
    }
#endif
    info["hades.sum.state"] = SeverityName(summary.state);
    info["hades.sum.code"] = summary.code;
    info["hades.sum.arg"] = summary.arg;
    info["hades.sum.todo"] = summary.todo;
    info["hades.sum.more"] = std::to_string(summary.more);
    info["hades.sum.head"] = summary.head;
    // Hades: the settings away from their defaults that change the picture of this video from the
    // film, in one line of the overview page, and their ids for its button, which puts exactly those
    // back (PlayerControl(HadesRestorePicture), after a question). Read twice a second at most, and only
    // while the page is shown or Check this setup plays a clip: some thirty lookups of the settings.
    {
      namespace PIC = KODI::SETTINGS::PICTURE;
      const auto component = CServiceBroker::GetSettingsComponent();
      const auto settings = component ? component->GetSettings() : nullptr;
      // (Hades: a setting that makes a video Dolby Vision counts only where it did: the video goes
      // out as Dolby Vision, made from what that setting makes it from, and its own choice is
      // Automatic. A choice for the video, "HDR output (this video)", overrides the settings: what it
      // overrode is neither named, nor counted, nor put back by the button)
      const unsigned scope = PIC::ScopeOf(
          hdrType, input.dvState, input.signal, dv("hades.dv.origin"),
          DVBRIDGE::GetOutputChoice() == DVBRIDGE::OutputChoice::AUTOMATIC);
      // (Hades: with the values that the picture profile of the video gives some of them, as they are
      // drawn: settings/HadesProfilesKodi.h; the profile is named after the line. The button puts back
      // what is saved away from its default: a value of the profile is not the setting's)
      const unsigned int video = DVBRIDGE::VideoNumber();
      const auto changedFor = [&settings, scope, video](bool effective)
      {
        return PIC::ChangedFor(
            scope,
            [&settings, effective, video](const char* id) -> std::optional<PIC::Value>
            {
              const auto s = settings ? settings->GetSetting(id) : nullptr;
              if (!s)
                return std::nullopt;
              return effective ? KODI::SETTINGS::PROFILES::EffectiveValueOf(*s, video)
                               : PIC::ValueOf(*s);
            });
      };
      const std::vector<PIC::Changed> changed = changedFor(true);
      info["hades.pic.changed"] = PIC::Line(changed, EstuaryWord);
      const size_t words = PIC::Words(changed).size();
      info["hades.pic.count"] = words ? std::to_string(words) : "";
      std::string ids;
      for (const PIC::Changed& c : changedFor(false))
        ids += (ids.empty() ? "" : ";") + c.setting;
      info["hades.pic.ids"] = ids;
      const auto decision = KODI::SETTINGS::PROFILES::DecisionOf(video);
#ifdef HAVE_DVBRIDGE
      // Readers need the whole decision under one revision, including the
      // processing of this picture. A summary or a page alone needs no copy.
      if (checking && publishing.values)
        readerPicture = PictureDetails(
            hdrType, info["hades.video.hdr10plus"] == "yes", profile, compat, dv("hades.dv.layers"),
            videoWidth, videoHeight, videoFps, processing, input.signal, modeHz, decision.get());
#endif
      info["hades.pic.profile"] = decision && decision->profile >= 0 ? decision->name : "";
      if (decision)
      {
        const auto word = [](uint32_t id, const std::string& english)
        {
          if (id != 413)
            return EstuaryWord(id, english);
          const auto& label = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
          return label.empty() ? english : label;
        };
        info["hades.pic.reason"] = KODI::SETTINGS::PROFILES::ProfileReason(*decision, word);
      }
    }
  }
  // Hades: the keys of the playback summary (utils/PlaybackSummary.h) are the video's while one
  // plays: where only the page closes they keep what they say (PublishPlaybackSummary() empties them
  // when the video ends), and a pass for the summary alone, the page closed, publishes them and
  // nothing else
  // A complete set of details gets a revision. Publish none during the writes,
  // when the last reader has left or while the video is changing.
  const uint64_t detailsEpoch = home->BeginPlayerInfo();
  if (detailsEpoch != m_detailsHomeEpoch)
  {
    m_detailsHomeEpoch = detailsEpoch;
    m_playerInfoPublished.clear();
    m_readerPicture.clear();
  }
  const bool summaryKept =
      m_playSummary.GetState() != KODI::UTILS::PLAYBACK_SUMMARY::State::NONE;
  for (const auto& [key, value] : info)
  {
    if (!publishing.values)
    {
      const bool ofSummary = KODI::UTILS::PLAYBACK_SUMMARY::IsKey(key);
      if (summary ? !ofSummary : (ofSummary && summaryKept))
        continue;
    }
    auto& published = m_playerInfoPublished[key];
    if (published != value)
    {
      if (publishing.flash && InfoFlashKey(key))
        m_infoFlash.Observe(key, published, value, now);
      home->SetProperty(key, value);
      published = value;
    }
  }
  // A summary by itself leaves all detail fields alone. Clear the record
  // once when the last reader leaves, even if the page stays open.
  if ((!summary || publishing.values) && readerPicture != m_readerPicture)
  {
    home->SetProperty("hades.video.picture", readerPicture);
    m_readerPicture = std::move(readerPicture);
  }
#ifdef HAVE_DVBRIDGE
  if (publishing.values && m_playSummary.CanSample(detailsVideo) &&
      detailsVideo == DVBRIDGE::VideoNumber())
  {
    const bool settled = m_playSummary.GetState() == KODI::UTILS::PLAYBACK_SUMMARY::State::READY;
    home->FinishPlayerInfo(detailsEpoch, settled);
  }
#else
  if (publishing.values)
    home->FinishPlayerInfo(detailsEpoch, false);
#endif
#ifdef HAVE_DVBRIDGE
  // Hades: (the text of the playback that a key asked for with the page closed; as the page opens, by its
  // dialog, once that has its controls)
  if (publishing.values && page && !opens)
    CHadesPanelActions::Published();
#endif
  // Hades: what changed is lit (hades.f.<key without "hades.">: 1) and put out again
  const auto flash = [home](const std::string& key, bool lit) {
    if (key.compare(0, 6, "hades.") == 0)
      home->SetProperty("hades.f." + key.substr(6), lit ? "1" : "");
  };
  if (publishing.flash)
    m_infoFlash.Update(now, flash);
  else
    m_infoFlash.Clear(flash);
  if (opening)
  {
    static bool said = false; // (the thread that presents the frames only)
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - now).count();
    CLog::Log(!said || ms >= 12.0 ? LOGINFO : LOGDEBUG,
              "Player information: its values published in {:.1f} ms of the thread that presents "
              "the frames, as it opened{}",
              ms, page ? "" : " (for \"Check this setup\")");
    said = true;
  }
  // Hades: ... and a pass for the playback summary alone (once a video, and once each change)
  if (summary && !publishing.values)
  {
    static bool summarySaid = false; // (the thread that presents the frames only)
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - now).count();
    CLog::Log(!summarySaid || ms >= 12.0 ? LOGINFO : LOGDEBUG,
              "Playback summary: its values published in {:.1f} ms of the thread that presents the "
              "frames, the player information closed",
              ms);
    summarySaid = true;
  }
}

// Hades: the HDR static metadata of the picture that a capture of the framebuffer of native Dolby
// Vision reads (GetCaptureFramebuffer()), for a copy of it mapped to SDR: the picture composed as
// the RPU says, within its source (mastering) display, with the L6 of the RPU as its light levels;
// in Low-Latency, the picture mapped to the peak and black of the display (the mapping that Hades
// took for it). From the thread that draws, as the capture taps are. Primaries are not given: the
// picture is BT.2020, as the capture is tagged.
bool CWinSystemGbmGLESContext::FillCaptureHdrMetadata(
    KODI::RENDERING::CAPTURE::CaptureResult& result)
{
#if defined(HAVE_DVBRIDGE)
  if (HasCaptureFramebuffer() && !m_outputHandover.HeldHdr10Tunnel())
  {
    if (!m_dvBridge || !m_dvBridge->GetPresentedDetail().valid)
      return false;
    const auto& d = m_dvBridge->GetPresentedDetail();
    const auto rational = [](double nits)
    { return AVRational{static_cast<int>(std::lround(nits * 10000.0)), 10000}; };
    AVMasteringDisplayMetadata display{};
    AVContentLightMetadata light{};
    bool hasLight = false;
    if (d.transport == 3)
    {
      if (!m_dvLowLatencyMappingSet || !(m_dvLowLatencyMapping.peak > 0.0f))
        return false;
      display.max_luminance = rational(m_dvLowLatencyMapping.peak);
      display.min_luminance = rational(std::max(m_dvLowLatencyMapping.black, 0.0f));
      light.MaxCLL = static_cast<unsigned int>(std::lround(m_dvLowLatencyMapping.peak));
      hasLight = true;
    }
    else
    {
      if (d.source[1] <= 0)
        return false;
      display.max_luminance = rational(PQToNits(d.source[1]));
      display.min_luminance = rational(PQToNits(std::max(d.source[0], 0)));
      if (d.l6[0] > 0)
      {
        light.MaxCLL = static_cast<unsigned int>(d.l6[0]);
        light.MaxFALL = static_cast<unsigned int>(std::max(d.l6[1], 0));
        hasLight = true;
      }
    }
    display.has_luminance = 1;
    result.hasDisplayMetadata = true;
    result.displayMetadata = display;
    result.hasLightMetadata = hasLight;
    result.lightMetadata = light;
    return true;
  }
#endif
  return CWinSystemGbm::FillCaptureHdrMetadata(result);
}
