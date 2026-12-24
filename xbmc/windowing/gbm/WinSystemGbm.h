/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "ContentType.h"
#include "DVPlusModeStart.h"
#include "DeepColourLock.h"
#include "DispResourceList.h"
#include "ForeignOutputState.h"
#include "HDR10PlusOutput.h"
#include "HDROutputRead.h"
#include "HDRSignal.h"
#include "HdrMoreBits.h"
#include "DVRefusedRun.h"
#include "LinkDepth.h"
#include "OutputFormat.h"
#include "ResolutionInPlace.h"
#include "RgbRange.h"
#include "VideoLayerBridge.h"
#ifdef HAVE_DVBRIDGE
#include "BootOptions.h"
#include "DVDisplaySignal.h"
#include "DisplayLook.h"
#include "FrlKeep.h"
#include "ModeChangeHold.h"
#endif
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "drm/DRMObject.h"
#include "drm/DRMUtils.h"
#include "drm/DVConverter.h"
#include "drm/DVTrial.h"
#include "drm/DRMWake.h"
#include "drm/LinkStatus.h"
#include "messaging/ApplicationMessenger.h"
#include "settings/lib/ISettingCallback.h"
#include "settings/lib/ISettingsHandler.h"
#include "threads/CriticalSection.h"
#include "threads/SystemClock.h"
#include "utils/DisplayInfo.h"
#include "windowing/WholeMultiple.h"
#include "windowing/WinSystem.h"
#include "windowing/gbm/DisplayLut.h"
#include "windowing/gbm/DisplayModeMemory.h"
#include "windowing/gbm/DisplaySwitch.h"
#include "windowing/gbm/LinkAgain.h"
#include "windowing/gbm/DisplayValues.h"
#include "windowing/gbm/DisplayWait.h"
#include "windowing/gbm/VrrVideo.h"

#include "platform/linux/input/LibInputHandler.h"

#include <array>
#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gbm.h>

extern "C"
{
#include <libavutil/mastering_display_metadata.h>
}

class IDispResource;

namespace KODI
{
namespace UTILS
{
class CDisplayInfo;
}
namespace WINDOWING
{
namespace GBM
{
class COutputHandover;
class CDRMAtomic;
class CDRMDisplayWatch;

class CWinSystemGbm : public CWinSystemBase, public ISettingCallback, public ISettingsHandler
{
public:
  CWinSystemGbm();
  ~CWinSystemGbm() override;

  const std::string GetName() override;

  bool InitWindowSystem() override;
  bool DestroyWindowSystem() override;

  bool ResizeWindow(int newWidth, int newHeight, int newLeft, int newTop) override;
  bool SetFullScreen(bool fullScreen, RESOLUTION_INFO& res, bool blankOtherDisplays) override;
  //! Hades: where the facts of RESOLUTION_IN_PLACE::InPlace() say so
  bool SetResolutionInPlace(RESOLUTION_INFO& res) override;
  //! Hades: after a wake from suspend, the mode is set again with the next frame where the
  //! kernel has the output off while Kodi had it on (DRMWake.h); the log says which case
  void OnSystemWake() override;
  //! Hades: ... and the same as soon as a frame is presented after the system slept, by its clocks
  //! (DRMWAKE::CSleepWatch), when OnSystemWake() has not come before it
  void LookForWake();

  void FlipPage(bool rendered, bool videoLayer, bool async);
  //! Tells the user that the TV input is in its HDMI 1.4 compatibility mode
  //! (CDisplayInfo::UhdLimitedToHdmi14()): at start, and when the display enters that state.
  //! Called for every frame: it waits for the skin, whose language files have the text.
  void NotifyLimitedInput();
  //! Hades: after a hot-plug event of the device in use, the display is looked at for its modes
  //! once that is quiet and nothing is in the way (ModeListRefresh.h). Called for every frame by
  //! the thread that draws, which posts the look to the application thread (RefreshModes()).
  //! While no such event came, nothing at all is done.
  void LookAtModes();
  /*!
   * \brief Hades: the link of the output, where the kernel marks it Bad (link-status, after a link
   *        training that failed): set up again as the kernel asks, by a commit that sets it Good and
   *        changes nothing else, a modeset of the output as it is (LinkStatus.h). Called for every
   *        frame by the thread that draws, which makes Kodi's commits; the link is read only after a
   *        hot-plug event of the device, once after each change of mode of Kodi's, and when a look
   *        that this asked for is due. Nothing at all otherwise.
   * \return true where the driver refused that commit while native output has the output: native
   *         output is disabled (DisableNativeDVOutput(), with what the driver said of it), and the
   *         caller gives the output back to the ordinary one now (LINK_STATUS::EndsNativeOutput())
   */
  bool LookAtLinkStatus();
  //! Hades: a commit of the ordinary output that is due and waits for a frame (CDRMAtomic::CommitDue():
  //! a change of mode that the driver refused, asked for again; the outputs that Kodi does not use
  //! turned off): where this pass draws none (frameComes false), the interface is marked dirty, so
  //! that the next pass draws one and its commit carries them. Called for every pass by the thread
  //! that draws; nothing while native Dolby Vision has the output.
  void AskFrameForCommit(bool frameComes);
  //! Hades: ... the look: the display probed, and where it has other modes, the resolutions made
  //! again of them, every choice the one a start makes with them (application thread)
  void RefreshModes();
#ifdef HAVE_DVBRIDGE
  //! How a transport frame is committed (see CDVAhead)
  struct DVFlip
  {
    //! in: an in-fence has been set for the commit (SetInFenceFd()); the commit then also
    //! asks for the out-fence of its flip
    bool fenced = false;
    //! in: ... and it is not to wait for its flip; out: the commit that was accepted did not
    bool ahead = false;
    //! out: it was refused with its fences, and then committed without them, the way that
    //! waits (what FlipDVBridgePage() returns is whether that one was accepted)
    bool refused = false;
    //! out: the frame was committed, and the driver took it neither way: it is not shown
    bool rejected = false;
    //! in: the HDR tunnel can enter with this video's HDR metadata
    bool entryReady = true;
  };
  //! \param withMode (Hades) a restoration goes out with the mode that is set for it, in the same
  //!        commit, instead of turning the output off and on in the mode of the video
  //! Hades: what Kodi's settings say now of the colour range and the colour format, for the end of
  //! native output (COutputHandover::SetHandBackIntents()): the user may have changed them while it
  //! lasted, and the commit that ends it carries them, not what was found
  void HandBackIntents(COutputHandover& state);
  bool FlipDVBridgePage(COutputHandover& state,
                        bool restore,
                        DVFlip* flip = nullptr,
                        bool withMode = false);
  //! Hades: the transport frame on the screen committed again as it is (its buffer, the
  //! properties of the transport), in a commit that waits for its flip: what paces a picture that
  //! is kept on the screen where no vblank can (video/dvkeepbycommit). False when it was refused,
  //! or there is no such frame.
  bool FlipDVBridgeAgain(COutputHandover& state);
  //! Hades: what keeps a transport frame from going out in the mode on the output without a
  //! modeset, as FlipDVBridgePage() commits one, asked before it is drawn
  //! (DVBRIDGE::EndOfStreamUnfit()); nullptr where nothing does
  const char* DVEndOfStreamUnfit() const;
  //! Hades: native Dolby Vision can be left with res, the mode that Kodi sets next, in one commit
  //! (see FlipDVBridgePage()), with every backend (CModeChangeHold::DVRestoreJoins()): the output
  //! is captured for native output and on, and res is another mode of the size of the window, not
  //! a 3D output. Hades: ... or of another size, after its window is made, where every change of
  //! mode goes out with the head turned off and on (DVRestoreInNewWindow())
  bool DVModeChangeJoins(const COutputHandover& state, const RESOLUTION_INFO& res) const;
  //! Hades: ... the second way: res needs a window of another size, on a connector where every
  //! change of mode goes out with the head turned off and on (CModeChangeHold::DVRestoreInNewWindow())
  bool DVRestoreInNewWindow(const COutputHandover& state, const RESOLUTION_INFO& res) const;
  //! Hades: ... and the resolution that Kodi goes back to when a video stops
  //! (CGraphicContext::SetFullScreenVideo()) is such a mode
  bool DVEndWaitsForMode(const COutputHandover& state) const;
  //! Wait for the GPU work of the frame: before a commit that carries no fence for it
  virtual void FinishDVBridgeRendering() {}
  //! Wait for the flip of the last transport frame, if its commit did not: before a commit
  //! that changes the output (nvidia-drm applies such a commit at once, and waits for the
  //! flips before it only then; the drivers that use the helpers of the kernel wait first)
  virtual void WaitDVBridgeFlip() {}
  //! Native Dolby Vision output is possible now. With anyMode, possible in a transport mode
  //! (3840x2160 at 23.976 to 60 Hz) even if the current mode is another one: that query does not
  //! change the verdict that is logged and shown in the player information.
  //! Hades: \param report (with anyMode) the question of what is told of the display: a failure
  //! that turned native output off until a later video does not count (DVBRIDGE::NativeStateOf())
  bool SupportsNativeDVOutput(bool anyMode = false, bool report = false) const;
  //! Hades: native output is Dolby Vision Low-Latency (player-led): it is turned on in the settings
  //! (videoscreen.hadesdvlowlatency, as read when the last video started) and the display offers Dolby
  //! Vision Low-Latency only (CDisplayInfo::SupportsLowLatencyDolbyVisionOnly(): a TV input in its
  //! game mode). A display that takes Dolby Vision Standard keeps it. Whether the output's driver can
  //! send it is for SupportsNativeDVOutput() to say ("lldriver").
  bool NativeDVLowLatency() const;
  //! Hades: how native output signals Dolby Vision to the display (DV_DISPLAY::SignalOf()): Low-
  //! Latency as NativeDVLowLatency() says, the HDMI 1.4b signalling as NativeDVHdmi14b() says, else
  //! the Standard mode
  DV_DISPLAY::Signal NativeDVSignal() const;
  //! Hades: a Dolby Vision video of profile 20 (a 3D film) that plays one view may go out natively:
  //! videoscreen.hadesdvprofile20, and the Yes of its trial (DVBRIDGE::NativeProfile())
  bool SendsDVProfile20() const { return TriedSettingOn(DV_TRIAL::Way::PROFILE_20); }
  //! Hades: native output is signalled with the HDMI 1.4b vendor InfoFrame: it is turned on in the
  //! settings (videoscreen.hadesdvhdmi14b, as read when the last video started) and the display
  //! asks for it (CDisplayInfo::SupportsHdmi14bDolbyVision(): TVs of 2016, LG OLED among them).
  //! Whether the output's driver can send it is for SupportsNativeDVOutput() to say
  //! ("hdmi14bdriver"); whether the display takes it, nobody can tell from here.
  bool NativeDVHdmi14b() const;
  //! Hades: the display's Dolby VSVDB as the Dolby Vision decisions read it (valid false without
  //! display information): the target of the mapping of Low-Latency
  UTILS::DolbyVideoBlock DVDolbyVideoBlock() const;
  //! Hades: native Dolby Vision output can be had with the settings as they are: possible in a
  //! transport mode (SupportsNativeDVOutput(true)), and not kept from every one by a refresh rate
  //! that is not adjusted to the video and is none of the transport's (Dolby Vision never changes
  //! the refresh rate the video gets). What is reported to add-ons (GetDisplayHDRCapabilities()).
  //! Hades: also after a failure that turned native output off until a later video, which is no
  //! property of the display (the log and the player information say it).
  bool NativeDVOutputReachable() const;
  //! Stop using native Dolby Vision output after a failure, until a later video tries it again:
  //! the next one after a first failure, then the one after 2, 4 and at most 8 videos, or the next
  //! one if the display changed (see DVNewVideo). Nothing enables it again during a video.
  //! Hades: \param code the reason code of the player information when the driver said nothing of
  //! a refusal (NativeDVOutputReason()), as "capture"; "failed" without one
  void DisableNativeDVOutput(const char* reason, const char* code = nullptr);
  //! Hades: HDR over the tunnel failed on this display: it is not tried again until the display
  //! changes, but once with the next video where the driver refused its frames
  //! (CHdr10TunnelRetry)
  //! (the failure of Dolby Vision is a different one: a tunnel that fails must not cost Dolby
  //! Vision its
  //! retries). Told in the log with what the driver said of it.
  void DisableHdr10Tunnel(const char* reason,
                          const char* code = nullptr,
                          bool refusedByDriver = false);
  bool Hdr10TunnelDisabled() const { return m_hdr10TunnelDisabled.load(); }
  //! Hades: the output that native output has captured is the one of HDR over the tunnel: what
  //! fails
  //! then is that, and DisableNativeDVOutput() turns it off instead of Dolby Vision
  virtual bool Hdr10TunnelOwnsOutput() const { return false; }
  bool NativeDVOutputDisabled() const { return m_dvDisabled.load(); }
  //! A new video starts, before its input and streams open (VideoPlayer): the display is looked at
  //! again and, when it changed, native output disabled by a failure is tried with this video. Only
  //! here and in DVVideoOpened(), so that whether native output is possible never changes in the
  //! middle of a video, whose decoder is set up for it or not when the video opens.
  //! \return whether the display is connected again or has another EDID (see
  //!         CheckDisplayChange(), which looks at every display)
  bool DVNewVideo();
  //! The video opened (its input and demuxer, before its streams): after a failure, it counts
  //! towards trying native output again. A video that does not open does not count.
  void DVVideoOpened();
  //! Native output has worked for a minute: after a later failure, the next video tries it again.
  void DVOutputWorked();
  //! A Dolby Vision video opened without native output (VideoPlayer): when the display offers Dolby
  //! Vision Low-Latency only, which native output does not use (a TV input in its game mode, or a
  //! display that has no other form), a notification tells the user why, and to turn the game
  //! settings off where they cause it, once for each state of the display
  //! (again after what native output depends on changes, or after a restart), instead of a silent
  //! fallback. Not while the display's information may be old (EDID not read, display gone).
  //! Hades: where the last check of the output keeps it away, that is said instead
  //! (TellOutputCheckRefusal()).
  void DVStreamWithoutNativeOutput();
  //! Hades: native output sends Dolby Vision Low-Latency because the display offers no other form (a TV input
  //! in its game mode, CDisplayInfo::SupportsLowLatencyDolbyVisionOnly()), not because the user asked for it:
  //! a notification tells the user, once while Kodi runs, that Hades maps the picture there and that, with
  //! the game settings of that input off, the TV maps it itself (Standard), as its own player does. The
  //! notification of DVStreamWithoutNativeOutput() covers the case where Low-Latency is not sent; nothing told
  //! a user whose video went out as Low-Latency that the TV's own mapping was one setting away (issue #8).
  void DVLowLatencyOnlyUsed();
  //! Short code of the reason why native Dolby Vision output is unavailable, from the last
  //! SupportsNativeDVOutput() verdict: settings (turned off by the user), failed, edid, invalid,
  //! legacy, display, output, range, rate or mode; empty if available. Hades: also converter (the
  //! display is on a DisplayPort output, or the driver found a converter in the path), driveredid
  //! (the driver does not take the display's Dolby Vision block), nomode (no 3840x2160 mode at 24
  //! to 60 Hz on this output), refresh (the refresh rate is not adjusted to the video, and the one
  //! set is not one of the transport), noratemode (the mode is not a transport mode, and the output
  //! has none at its refresh rate: DVBRIDGE::ModeReason()), and, in place of failed when the driver
  //! said why it refused (DVBRIDGE::REFUSED::Code()): sink, frl, link, rate, output or refused; or
  //! capture (the output lacks something that native output needs: COutputHandover::TakeOver()).
  //! Hades: lloff (the display offers Dolby Vision Low-Latency only, and it is turned off) and
  //! lldriver (the driver cannot send it); hdmi14bdriver (the HDMI 1.4b signalling is turned on for
  //! a display that asks for it, and the driver cannot send it).
  std::string NativeDVOutputReason() const;
  //! The Dolby Vision modes the display advertises. See DV_DISPLAY::DisplayState().
  //! An unrecognized interface is distinct from a display that offers only Low-Latency.
  std::string DisplayDolbyVisionSupport() const;
  //! Hades: the version of Dolby Vision display management of the display's block that advertises
  //! Dolby Vision Standard (2 and up), 0 without one or without display information: which content
  //! mapping the display reads.
  unsigned int DisplayDolbyVisionDmVersion() const;
  //! Hades: the display's model as its EDID names it (its maker when it names no model), from
  //! the same display information; empty when there is none, or the EDID names neither
  std::string DisplayModel() const;
  //! The display takes native Dolby Vision output at this refresh rate: at 2160p up to 30 Hz only
  //! with a version 1 Dolby Vision block that does not advertise 2160p60.
  bool NativeDVTakesRate(double refresh) const;
#endif
  //! Hades: the display information that the player information says what the display declares
  //! from (hades.tv.*): that of the Dolby Vision decisions, which DisplayModel() names, else Kodi's
  std::shared_ptr<const UTILS::CDisplayInfo> DeclaredDisplay() const
  {
    auto info = DVDisplayInfo();
    return info ? info : DisplayInfo();
  }

  bool CanDoWindowed() override { return false; }
  void UpdateResolutions() override;

  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;
  void OnSettingsLoaded() override; //!< Hades: at Kodi's start, and with each profile

  bool UseLimitedColor() override;

  bool Hide() override;
  bool Show(bool raise = true) override;
  void Register(IDispResource* resource) override;
  void Unregister(IDispResource* resource) override;

  bool SetVideoOutput(const VideoPicture* videoPicture) override;

  void SetColorimetry(const VideoPicture* videoPicture) override;
  KODI::UTILS::Colorimetry GetColorimetry() const override { return m_colorimetry; }
  KODI::UTILS::Eotf GetEotf() const override { return m_eotf; }
  bool SetHDR(const VideoPicture* videoPicture) override;
  //! Hades: the HDR static metadata of the picture whose HDR signalling SetHDR() left on the
  //! output: the picture it was given (the video's, or the one made for the output from it), as
  //! its own (before what videoscreen.hadeshdr10limiton tells the display)
  bool FillCaptureHdrMetadata(KODI::RENDERING::CAPTURE::CaptureResult& result) override;
  //! Hades: what the video says of itself (GetSourceColour()) is that of this picture. SetHDR()
  //! takes it from the picture it is given; a renderer that gives SetHDR() a picture made for the
  //! output (an HDR10 or HLG picture mapped to SDR, or adapted to the display) tells the picture of
  //! the video after it.
  void NoteSourceColour(const VideoPicture* picture);
  void SetHDRFrame(const KODI::WINDOWING::HDRFrame& frame) override;
  bool SupportsLiveHDRMetadata() const override { return m_liveHdrMetadata; }
  bool TakeHDRMetadataKept() override { return m_masteringKept.exchange(false); }
  void SetHDR10Plus(const std::optional<std::array<uint8_t, 27>>& payload) override;
  bool IsHDRDisplay() override;
  CHDRCapabilities GetDisplayHDRCapabilities() const override;
  bool SupportsHDRYCbCr420Choice() const override { return m_hdrYCbCr420Choice; }
  bool SupportsHDRDepthChoice() const override { return m_hdrDepthChoice; }
  bool SupportsOutputFormatChoice() const override { return m_outputFormatChoice; }
  bool SupportsHdrRangeChoice() const override { return m_hdrRangeChoice; }
  bool SupportsHdr10TunnelChoice() const override { return m_hdr10TunnelProperty; }
  bool SupportsDeepRgbChoice() const override
  {
    return m_hdr10TunnelProperty && m_DRM && m_DRM->DriverName() == "amdgpu";
  }
  bool SupportsMaxBitsChoice() const override { return m_maxBitsChoice; }
  bool SupportsPassiveDeepChoice() const override { return m_linkAmdgpuDualMode; }
  bool SupportsHdmiVrrChoice() const override { return m_hdmiVrrChoice; }
  bool SupportsVrrVideoChoice() const override { return m_vrrVideoChoice; }
  bool SupportsAmdHdr10PlusVrr() const override;
  bool SupportsHdr10PlusDpChoice() const override;
  bool SupportsDVTryDisplayChoice() const override;
  bool SupportsContentTypeChoice() const override { return m_contentTypeChoice; }
  bool TakeVideoAtOwnRate(float fps,
                          bool is3D,
                          bool nativeDV,
                          bool progressive,
                          KODI::WINDOWING::WholeMultipleVideo video,
                          RESOLUTION& gui,
                          bool automatic,
                          RESOLUTION sized) override;
  void EndVideoAtOwnRate() override;
  void ForgetVideoAtOwnRate() override;
  int64_t ResolutionClockKHz(RESOLUTION res) const override;
  bool DoubledMode(RESOLUTION base, bool ntsc, RESOLUTION_INFO& made) const override;
  bool StereoIsTold(RESOLUTION res) const override;
  int DoubledModeOutcome() const override;
  KODI::WINDOWING::VIDEO_SIZE::VrrLink VideoModeLink() const override;
  std::string ScreenModeFor(const std::string& setting) override;
  //! Hades: when a change of mode was given up because the driver kept refusing it, while no other one was made since
  std::optional<std::chrono::steady_clock::time_point> ModesetRefusedAt() const;
  void ScreenModeChosen(const std::string& mode) override;
  bool EndDisplayWait() override;
  //! Hades: the 3D LUT of a kind of the display in use (DisplayLut.h): the one noted for it, or, where the display is
  //! not known by its EDID, the setting's (given). Any thread.
  std::string DisplayLutPath(KODI::WINDOWING::GBM::DISPLAY_LUT::Kind kind, const std::string& setting);
  //! Hades: ... the key of the display in use (empty: not known by its EDID)
  std::string DisplayLutKey() const;
  //! Hades: ... the files of all the displays that were seen, and one that was deleted, taken from all of them (any thread)
  std::vector<std::string> DisplayLutPaths();
  void ForgetDisplayLut(const std::string& path);
  float VideoRefreshOverride() const override { return m_vrrRefresh.load(); }
  //! Hades: the times of the flips of a video at its own rate, where Kodi times them
  //! (VRR_VIDEO::Pacing FLIP_TIME and TIMER): slot n is at first + n * period ns of CLOCK_MONOTONIC.
  //! CVideoSyncGbm makes them the vblanks of Kodi's clock. False otherwise. Any thread.
  bool VrrClockSlots(int64_t& first, double& period) const;
  //! Hades: what became of VRR for the video at its own rate (VRR_VIDEO::Applied), for the player
  //! information. Any thread.
  KODI::WINDOWING::GBM::VRR_VIDEO::Applied VrrVideoApplied() const
  {
    return static_cast<KODI::WINDOWING::GBM::VRR_VIDEO::Applied>(m_vrrApplied.load());
  }
  //! Hades: the frame rate of the video whose VRR did not come on (0: none), for the player
  //! information: whether the mode it plays in has its rate. Any thread.
  double VrrVideoRefusedFps() const { return m_vrrRefusedFps.load(); }
  //! Hades: the rate of the flips of the video at its own rate as the out-fences measured them
  //! (VRR_VIDEO::CFlipRate; 0: not measured yet, or no video at its own rate), the rate asked for
  //! and how many times each picture goes, for the player information. Any thread.
  double VrrVideoMeasuredHz() const { return m_vrrMeasuredHz.load(); }
  double VrrVideoAskedHz() const { return static_cast<double>(m_vrrRefresh.load()); }
  int VrrVideoMultiple() const { return m_vrrMultipleNow.load(); }
  bool SupportsHDRMoreBits() const override; // (Hades: HdrMoreBits.h)
  bool SupportsHDRDeepColour() const override; // (Hades: HdrMoreBits.h)
  bool SupportsAviUnderscan() const override; // (Hades: AviUnderscan.h)
  //! Hades: what is known with certainty of the depth of the link with HDR10 on in the mode of
  //! this resolution, on this display, with the settings as they are now (WholeMultiple.h): for
  //! the whole-number multiples of the frame rate in the whitelist. Any thread.
  KODI::WINDOWING::WholeMultipleDepthFact HdrDepthInMode(const RESOLUTION_INFO& info) const;
  //! Hades: where the display asks for the HDMI 1.4b Dolby Vision signalling
  //! (DV_DISPLAY::OffersHdmi14b(), of the display information of the Dolby Vision decisions)
  bool SupportsDVHdmi14bChoice() const override;
  //! Hades: the connector has DVBRIDGE_DV_CONVERTER (a port that can carry the tunnel through the
  //! converter of its board; read when the output is chosen)
  bool SupportsDVConverterChoice() const override { return m_dvConverterChoice; }
  //! Hades: the test of Dolby Vision through the converter behind the output (DVConverter.h), from
  //! its setting: a test pattern, and a question that goes away by itself after 15 seconds
  void TestDVConverter() override;
  //! Hades: videoscreen.hadesdv1080 or videoscreen.hadeshdr10plusdp changed: turned on, its trial
  //! with the display in use starts
  void TriedSettingChanged(const std::string& setting, bool on) override;
  //! Hades: the sizes that native output may go out in now (DVBRIDGE::Rasters). Any thread.
  DVBRIDGE::Rasters DVRasters() const;
  //! Hades: the connector names the kernel option of the boot menus of that setting (read when the
  //! output is chosen: CBootOptions)
  bool OffersBootOption(std::string_view setting) const override
  {
    return m_bootOptions.Offers(setting);
  }
  //! Hades: these are the boot options of this window system (a question posted for them)
  bool IsBootOptions(const CBootOptions* options) const { return options == &m_bootOptions; }
  //! Hades: the setting of Dolby Vision for the menus is shown: the display takes Dolby Vision Standard
  //! (as the Dolby Vision decisions read it) and the resolution of the GUI is 3840x2160
  bool SupportsDVMenusChoice() const override;
  //! Hades: the display declares Dolby Vision (its display information, as the Dolby Vision
  //! decisions read it)
  bool SupportsDVDisplay() const override;
  bool TakesDVTiming(const RESOLUTION_INFO& res) const override;

  // holding the returned reference defers video plane teardown until it is released
  std::shared_ptr<CVideoLayerBridge> GetVideoLayerBridge() const { return m_videoLayerBridge; }
  void RegisterVideoLayerBridge(std::shared_ptr<CVideoLayerBridge> bridge)
  {
    m_videoLayerBridge = std::move(bridge);
  };

  CGBMUtils::CGBMDevice& GetGBMDevice() const { return m_GBM->GetDevice(); }
  std::shared_ptr<CDRMUtils> GetDrm() const { return m_DRM; }

  std::vector<std::string> GetConnectedOutputs() override;
  //! Hades: each by the name that its display gives itself (CDRMUtils::GetOfferedOutputs()), and
  //! Default in the language of the user
  std::vector<OutputOption> GetConnectedOutputOptions() override;
  std::string GetMissingOutputLabel(const std::string& output) override;
  /*!
   * \brief Hades: the Monitor setting names another output. Where a start of Kodi would take
   *        another output of the device in use, Kodi moves to it now (MoveOutputTo()), from the
   *        thread that draws, while nothing plays: the question to keep it follows (MOVED).
   *        Where it would take an output of another device, or the move cannot be made while Kodi
   *        runs, the user is asked whether to start Kodi again now, which takes it (DONE: the
   *        setting names it from then on). Nothing changes where a start would take the output in
   *        use (DONE). While something plays (a video or music), the setting keeps what it had,
   *        and no start of Kodi is offered either: it would end what plays (REFUSED). The same is
   *        done while the output still finishes a change of its own (OutputMoveBlocked()), with
   *        a notification that says so.
   */
  ScreenChange ChangeScreen(const std::string& screen, bool reverting) override;
  //! Hades: the picture goes to the next display of the graphics card in use, for this run of Kodi:
  //! the Monitor setting stays as it is (DisplaySwitch.h, WinSystemGbmDisplaySwitch.cpp)
  void SwitchDisplay() override;
  std::string SwitchDisplayLabel() override;
  //! ... the next step of it, once for each frame, while there is one: posted to the application
  //! thread, which makes it between two frames. Called by the thread that draws.
  void TickDisplaySwitch();

  // Hades: stereoscopic 3D over HDMI (see drm/DRMStereo.h)
  bool GetStereoOutputMode(RESOLUTION res, RenderStereoMode mode, RESOLUTION_INFO& info) override;
  RenderStereoMode GetStereoOutputArrangement(RenderStereoMode wanted, bool automatic) override;
  bool StereoFramePackingRefused() const override { return m_stereoRefusedFramePacking; }
  bool RetryRefusedStereoOutput() override;
  bool OffersStereoWholeEyes() const override { return true; }
  bool SetStereoWholeEyes(bool asked) override;
  //! Hades: where the facts of STEREO::InPlace() say so
  bool SetStereoModeInPlace(RESOLUTION_INFO& res) override;
  /*!
   * \brief Hades: whether the display is told SDR while an SDR picture goes out in BT.2020
   *        (KODI::UTILS::SDRWIDE)
   *
   * An SDR picture that goes out in BT.2020 after an HDR10 one keeps the colorimetry of the
   * output. Where the HDR signalling then only stops (HDR_OUTPUT_METADATA taken away: i915 and
   * amdgpu send no InfoFrame of HDR any more), a display that keeps the gamut may stay in PQ: an
   * LG G5 did (CroqueMr's build, commit dd2c267ccd). Here the display is told SDR as CTA-861 has
   * it, by an HDR InfoFrame whose EOTF is that of SDR (0) and whose metadata of type 1 is
   * otherwise zero, for as long as the SDR picture goes out in BT.2020, where the display declares
   * that EOTF and those metadata; it goes with the end of that picture. Not with nvidia-drm, whose
   * NVKMS tells the display SDR itself at the end of HDR (nvkms-hdmi.c), nor where the settings
   * have no HDR display, nor while an HDR picture has the property.
   * \param on an SDR picture goes out in BT.2020 now; false: it goes out no more
   */
  void SetSdrSignal(bool on);
  //! Hades: the HDR_OUTPUT_METADATA queued is the one that says SDR (SetSdrSignal())
  bool SdrSignalQueued() const
  {
    return m_sdrSignalId != 0 && m_queuedHdrMetadata.value_or(0) == m_sdrSignalId;
  }
  bool HasStereoDisplay() override { return m_stereoDisplay.load(); }
  bool ShowsTwoPictures() override;
  //! Hades: the 3D output as it is, for the player information (STEREO::ShownOf()): the layout of
  //! the mode that the output was last seen in, the InfoFrame that the driver has from Kodi, and how
  //! the eyes are drawn. Only on the thread that draws, which keeps all three.
  STEREO::Shown StereoOutputShown();

protected:
  void OnLostDevice();
  //! Hades: what the EDID of the display says of 3D, as SetStereoEdid() keeps it (under its lock)
  STEREO::Edid3D StereoEdid() const
  {
    std::unique_lock lock(m_infoLock);
    return m_stereoEdid;
  }
  //! Hades: the EDID of the display declares BT.2020 RGB (its CTA colorimetry data block), and the
  //! connector has the Colorspace property with the value BT2020_RGB: what an SDR video of BT.2020
  //! sent as it is needs (KODI::UTILS::SDRWIDE)
  bool DisplayDeclaresBt2020Rgb() const;
  bool ConnectorOffersBt2020Rgb() const;
  //! Hades: ... DCI-P3 RGB (SMPTE ST 2113 RGB in the block), and the value DCI-P3_RGB_D65: what HDR mapped to SDR in
  //! that container needs
  bool DisplayDeclaresP3Rgb() const;
  bool ConnectorOffersP3Rgb() const;
  //! Hades: the display told DCI-P3 RGB (D65) (the Colorspace DCI-P3_RGB_D65), as SetColorimetry() tells another
  void SetColorimetryP3D65();
  //! Hades: the Colorspace of the connector set to scanout, the colorimetry of the picture being source
  void ApplyColorimetry(KODI::UTILS::Colorimetry source, KODI::UTILS::Colorimetry scanout);
  //! Hades: a change of mode that the driver kept refusing was given up (CModesetRetry)
  void AnnounceModesetGivenUp();
  void OnResetDisplay();
  //! \brief Queue again the colorimetry and the HDR metadata that were queued last: the driver
  //! takes them with a flip, and they are dropped with a flip that it refuses.
  void RequeueOutputProperties();
  //! \brief Hades: once the request that carried a change of the HDR signalling is finished, the
  //! state (GetEotf(), the blob, what a modeset queues again) is what the kernel took
  //! (CHDRSignal::Settle()): a commit that the driver refused left the output as it was. From the
  //! thread that draws.
  void SettleHDR();
  void SetHDRLight(const KODI::WINDOWING::HDRLight& light, bool tunnel);
  //! Hades: the output stays with the mastering display of the picture before
  void MasteringKept();
  //! \brief Hades: what the output signals as its transfer function, as the driver holds it: the
  //! EOTF of the blob of HDR_OUTPUT_METADATA, read once for each id of the blob (CHDROutputRead),
  //! not what Kodi asked for (GetEotf()). From the thread that draws.
  CHDROutputRead::Eotf ReadOutputEotf();
  //! ... of the blob that has this id (none: the connector has no such property)
  CHDROutputRead::Eotf ReadOutputEotfOf(std::optional<uint64_t> id);
  //! Hades: the end of the HDR signalling that the driver refused, asked for again with the frame
  //! that is about to be committed, where CHDRSignal::EndRetry says so. From the thread that draws.
  void AskHDREndAgain();
  //! \brief A video is being set up, the output is being put back after one, or its mode is
  //! being set: the outputs are not looked at for a while after it (CDRMDisplayWatch). From
  //! the thread that draws.
  void VideoSeen();
  //! \brief Hades: for the player information, from the thread that draws: the HDR10+ payload
  //! that the display is sent (CHDR10PlusOutput::Sent(), from the value of HDR10PLUS_VSIF that the
  //! kernel keeps), nothing when none is; and whether the last frame handed to SetHDR10Plus()
  //! carried HDR10+ metadata (of its own, or of the pictures before it: CGap)
  std::optional<std::array<uint8_t, 27>> HDR10PlusSent() const;
  bool HDR10PlusInVideo() const { return m_hdr10PlusInVideo; }
  //! Hades: ... and why they do not go out (CHDR10PlusOutput::NotSentWhy()); empty where they do, or
  //! the frames carry none
  std::string HDR10PlusNotSentWhy() const;
  //! Hades: HDR10+ metadata are queued for the display (CHDR10PlusOutput::Active())
  bool HDR10PlusQueued() const { return m_hdr10Plus.Active(); }
#ifdef HAVE_DVBRIDGE
  //! Retry the HDR metadata discarded with a rejected entry into the HDR tunnel.
  bool RequeueHdr10TunnelEntry();
  void RetryHdr10TunnelLight();
#endif
  //! \brief Hades, for the player information: why the display is not told that the HDR video that
  //! plays is HDR (CHDRSignal::Reason as a word: noprop, noedid, nostatic, noeotf, noblob,
  //! notqueued; or setting: HDR is off in the display settings); empty while it is told, or when
  //! the video is not HDR. From any thread.
  std::string HdrNotSentCode() const;
  //! \brief Hades, for the player information: what the video that plays says of itself, as it was
  //! when SetHDR() was given its picture: its colour (primaries, AVCOL_PRI_*, whether Kodi chose
  //! them, the range; PLAYERINFO::ColourText() says them, in the words of the interface where
  //! they are shown), its matrix, its mastering display (max / min, cd/m2) and its light levels
  //! (MaxCLL / MaxFALL, -1 where the video gives none: PLAYERINFO::LightLevelsText() says them); an
  //! empty part is not given. Nothing while no video plays (known is false). From any thread.
  //! (Hades: and its transfer function as a number, AVCOL_TRC_*, -1 while no video plays, for
  //! what the video is where its stream does not say: PLAYERINFO::SourceHdrType())
  struct SourceColour
  {
    bool known = false;
    int primaries = -1;
    bool primariesAssumed = false;
    bool fullRange = false;
    std::string matrix;
    std::string mastering;
    int maxCll = -1;
    int maxFall = -1;
    int transfer = -1;
  };
  SourceColour GetSourceColour() const;
  //! Hades: the application version of the HDR10+ metadata that may go out to this display: the
  //! version its block declares, 1 at most (what Kodi codes), where the connector has
  //! HDR10PLUS_VSIF; -1 where none may (CHDR10PlusOutput::VersionFits())
  int HDR10PlusOutputVersion() const;
  //! Hades: that connector sends HDR10+: it has HDR10PLUS_VSIF and, where it takes a request
  //! (HDR10PlusOnRequest()), that is on for this display. HDR10+ on its way out asks this once a
  //! frame: no setting and no file is read for it but once a video.
  bool HDR10PlusSends(CDRMConnector& connector) const;
  bool HDR10PlusOnRequest(CDRMConnector& connector) const;
  //! Hades: the request of this frame is the commit of the mode of the video, with its HDR
  //! signalling: an HDR10+ payload goes with it (CHDR10PlusOutput::WithMode())
  bool HDR10PlusWithModeNow() const;
  /*!
   * \brief Hades: HDR10+ starts in the middle of a video whose mode went out without it (the user
   *        chose "Dolby Vision as HDR10+" for the video): how it can start on this output
   *        (CDVPlusModeStart::ForMidVideo()), and where that is MODE_AGAIN, the next commit set up
   *        for it: the mode again, with the HDR signalling of the video (RequeueOutputProperties())
   *        and the first HDR10+ frame, as the start of a video does (CHDR10PlusOutput::WithMode());
   *        a refusal of HDR10+ earlier in the video is forgotten for it
   *        (CHDR10PlusOutput::NewVideo())
   * \param what for the log: the driver, the mode and its rate
   */
  CDVPlusModeStart::MidVideo HDR10PlusStartMidVideo(std::string& what);
  //! Hades: the mode on the screen, for CCtaVicKept
  CCtaVicKept::Mode CtaVicMode() const;
  //! Hades: nvidia-drm puts the CTA VIC of the mode on the screen in the AVI InfoFrame at the first
  //! HDR10+ frame, for this display (CDVPlusModeStart::NeededForNvidia())
  bool HDR10PlusChangesAviAfterMode() const;
  //! Hades: the video of the frames that SetHDR10Plus() is given will send HDR10+ although the
  //! frame has no payload yet (Dolby Vision sent as HDR10+, measured once drawn)
  virtual bool HDR10PlusExpected() const { return false; }
  //! Hades: an HDR picture of the video goes out as SDR, by the user's choice (videoscreen.hadeshdrassdr,
  //! DVBRIDGE::HdrAsSdrFor()): SetHDR() takes it as an SDR picture, without HDR signalling
  virtual bool HdrSentAsSdr(const VideoPicture& /*picture*/) const { return false; }
  //! Hades: HDMI VRR left off in the mode set of an HDR10+ video (CHdmiVrrOff): asked for by
  //! SetHDR10Plus() for the commit of the mode of the video, staged in each commit with a mode set
  //! (StageHdmiVrrOff()), and what came of it said after the commit (HdmiVrrOffCommitted())
  //! Hades: the colour format and the depth of the link that the user chose (OutputFormat.h): the
  //! output has "color format" / Kodi sets "max bpc" by the choice; staged in each commit with a
  //! mode
  //! set (StageOutputFormat(), QueueLinkDepth()), and what came of it said after the commit
  //! (OutputFormatCommitted()). The keys name a mode and a value: a choice that the driver refused
  //! for
  //! a mode is not asked again for it.
  bool m_outputFormatChoice = false;
  //! Hades: the connector has DVBRIDGE_HDR10_TUNNEL_LAB (ReadOutputFormat())
  bool m_hdr10TunnelProperty = false;
  std::atomic<bool> m_hdr10TunnelDisabled{false};
  CHdr10TunnelRetry m_hdr10TunnelRetry; //!< Hades: under m_dvRetryLock
  std::string
      m_formatProperty; //!< "color format" (Linux 7.3) or NV_CONNECTOR_COLOR_FORMAT (NVIDIA)
  bool m_formatNvidia = false;
  std::string m_formatNoValueTold; //!< the choice that has no value on this driver, told once
  bool m_maxBitsChoice = false;
  std::optional<uint64_t> m_formatStaged;
  std::string m_formatStagedKey;
  std::string m_formatRefusedKey;
  std::string m_formatToldKey;
  std::string m_bitsStagedKey;
  std::string m_bitsRefusedKey;
  void ReadOutputFormat(CDRMConnector& connector);
  //! Hades: the name of the value of the colour format property for a choice (empty: none)
  std::string FormatValueName(OUTPUT_FORMAT::Format format) const;
  void StageOutputFormat();
  //! Hades: the value of the colour format property for the user's choice (nothing: left to the
  //! kernel, and the log said why, once); format is the choice
  std::optional<uint64_t> ChosenOutputFormat(CDRMConnector& connector,
                                             OUTPUT_FORMAT::Format& format);
  void OutputFormatCommitted();
  std::string OutputModeKey() const;
  //! Hades: HDR at more than 8 bits where NVIDIA's driver would send RGB at 8 (HdrMoreBits.h): for
  //! each mode of this session, the most that is left for it where the display did not lock onto
  //! more (CWinSystemGbmGLESContext::LookForHdrLock()); and what the parameters asked for the mode
  //! of the last request that signals HDR (QueueLinkDepth())
  std::map<std::string, HDR_MORE_BITS::Level> m_hdrMoreBitsCap;
  std::string m_hdrMoreBitsKey;
  HDR_MORE_BITS::Level m_hdrMoreBitsAsked = HDR_MORE_BITS::Level::RGB8;
  //! ... the level for the mode being set, from the settings and that most, written to nvidia-modeset
  void ApplyHdrMoreBits();
  //! Hades: "underscanned" in the AVI InfoFrame of every picture (AviUnderscan.h): to be looked at
  //! from PresentRender(), at Kodi's start and after each change of the setting (OnSettingChanged(),
  //! which can run on another thread)
  std::atomic<bool> m_aviUnderscanLook{true};
  bool m_hdmiVrrOffWanted = false;
  std::optional<uint64_t> m_hdmiVrrOffStaged;
  //! ... and, in every mode set that Kodi makes, while "HDMI variable refresh rate (VRR)" is off
  //! (videoscreen.hadeshdmivrr): the staged value came from the setting (for the log)
  bool m_hdmiVrrOffBySetting = false;
  //! ... the two settings of VRR as the menus last saw them ("HDMI variable refresh rate (VRR)" and
  //! "Video at its own rate with VRR"): a change of them while the menus show goes out at once, with
  //! a mode set of its own (CHdmiVrrOff::ModesetForSetting())
  std::optional<std::pair<bool, int>> m_hdmiVrrSettingsSeen;
  //! ... that mode set was asked for by such a change (for the log)
  bool m_hdmiVrrOffForSetting = false;
  //! Hades: NV_HDMI_FRL_KEEP (FrlKeep.h): the modes of videos stay on HDMI FRL while the menus need
  //! it; staged in each commit with a mode set (StageFrlKeep()), what came of it said after the
  //! commit (FrlKeepCommitted()); not asked for while the menus go to a TMDS mode after a hang
  //! (m_frlKeepBlocked, set by CWinSystemGbmGLESContext::FallBackToTmdsMode())
  std::optional<uint64_t> m_frlKeepStaged;
  bool m_frlKeepModeset = false;
  //! (read on other threads as well)
  std::atomic<bool> m_frlKeepBlocked{false};
  KODI::WINDOWING::GBM::FRL_KEEP::Why m_frlKeepWhy =
      KODI::WINDOWING::GBM::FRL_KEEP::Why::MENUS_FIT_TMDS;
  int64_t m_frlKeepMenusKHz = 0;
  std::string m_frlKeepMenus;
  //! ... and the mode of the mode set, with its pixel clock (FRL_KEEP::ForMode())
  int64_t m_frlKeepModeKHz = 0;
  std::string m_frlKeepMode;
  //! ... the connector has NV_HDMI_VRR_OFF: the setting is shown (ReadOutputFormat())
  bool m_hdmiVrrChoice = false;
  //! ... the settings: true leaves HDMI VRR to the driver ("HDMI variable refresh rate (VRR)" on, or
  //! "Video at its own rate with VRR" where it takes this display); both off by default
  bool HdmiVrrAllowedBySetting() const;
  //! Hades: the mode of the menus of each display (DisplayModeMemory.h), read once; what was said
  std::mutex m_displayModesLock;
  KODI::WINDOWING::GBM::DISPLAY_MODES::CDisplayModeMemory m_displayModes;
  bool m_displayModesRead = false;
  std::string m_displayModesTold;
  std::string DisplayModeKey() const;
  //! Hades: the display that Kodi shows on, as DisplayInfo() has it (the player information)
  std::shared_ptr<const UTILS::CDisplayInfo> ShownDisplayInfo() const { return DisplayInfo(); }
  void WriteDisplayModes();
  //! Hades: the 3D LUTs of each display (DisplayLut.h, videoscreen.hadeslut3dsdr and videoscreen.hadeslut3dhdr): read
  //! once from special://profile/hades-display-luts.txt; a LUT chosen in the settings is noted for the display in use
  //! (OnSettingChanged()); the settings show the LUTs of the display in use, set again on the main thread when Kodi
  //! comes to another display (DisplayLutsFollow(), ShowDisplayLuts()), during which nothing is noted
  std::mutex m_displayLutsLock;
  KODI::WINDOWING::GBM::DISPLAY_LUT::CDisplayLutMemory m_displayLuts;
  bool m_displayLutsRead = false;
  std::string m_displayLutsShown; //!< the display whose LUTs the settings show (its key)
  std::string m_displayLutsNext; //!< ... and the one they are to show (ShowDisplayLuts())
  bool m_displayLutsShowing = false; //!< ShowDisplayLuts() sets the settings (main thread)
  void ReadDisplayLuts(); //!< (with m_displayLutsLock)
  void WriteDisplayLuts(); //!< (with m_displayLutsLock)
  void DisplayLutsFollow(const std::string& key);
  static void ShowDisplayLuts(void* userptr);
  KODI::MESSAGING::ThreadMessageCallback m_displayLutsCallback{ShowDisplayLuts, this};
  //! Hades: the wait of each display on each connection after a change of mode (DisplayWait.h,
  //! videoscreen.hadesdisplaywait): noted, and shown in the settings, as the 3D LUTs are
  std::mutex m_displayWaitsLock;
  KODI::WINDOWING::GBM::DISPLAY_MODES::CDisplayModeMemory m_displayWaits;
  bool m_displayWaitsRead = false;
  std::string m_displayWaitShown; //!< the display whose wait the setting shows (its key)
  bool m_displayWaitShowing = false; //!< ShowDisplayWait() sets the setting (main thread)
  std::string DisplayWaitKey() const;
  void ReadDisplayWaits(); //!< (with m_displayWaitsLock)
  void WriteDisplayWaits(); //!< (with m_displayWaitsLock)
  //! The wait of the display in use, in ms (0: none)
  int DisplayWaitMs();
  void DisplayWaitFollow();
  // Hades (3.0): what the settings say of a display, kept for each one (DisplayValues.h): the display whose values the
  // settings show, the one that they are to show, and while they are set to them, during which nothing is noted
  std::mutex m_displayValuesLock;
  KODI::WINDOWING::GBM::DISPLAY_VALUES::CDisplayValues m_displayValues;
  bool m_displayValuesRead = false;
  std::string m_displayValuesShown;
  std::string m_displayValuesNext;
  bool m_displayValuesShowing = false;
  void ReadDisplayValues(); //!< (with m_displayValuesLock)
  void WriteDisplayValues(); //!< (with m_displayValuesLock)
  bool OnSettingChanging(const std::shared_ptr<const CSetting>& setting) override;
  void NoteDisplayValue(const std::shared_ptr<const CSetting>& setting);
  void DisplayValuesFollow(const std::string& key);
  static void ShowDisplayValues(void* userptr);
  KODI::MESSAGING::ThreadMessageCallback m_displayValuesCallback{ShowDisplayValues, this};
  //! Hades (3.0): the shape of the user's screen (ScreenShape.h), from the settings to all that is drawn; a change of it is
  //! told to the windows on the main thread
  void ScreenShapeFollow();
  static void TellScreenShape(void* userptr);
  KODI::MESSAGING::ThreadMessageCallback m_screenShapeCallback{TellScreenShape, this};
  static void ShowDisplayWait(void* userptr);
  KODI::MESSAGING::ThreadMessageCallback m_displayWaitCallback{ShowDisplayWait, this};
  //! ... the one that is on (the thread that draws)
  KODI::WINDOWING::GBM::DISPLAY_WAIT::CDisplayWait m_displayWait;
  KODI::WINDOWING::GBM::DISPLAY_WAIT::CSignalChange m_signalChange;
  bool m_displayWaitTold = false; //!< its notice is up
  //! Hades: the refresh rates of all the modes of the display, progressive and 2D
  std::vector<double> DisplayRefreshes() const;
  //! Hades: VRR_VIDEO::AutoForDisplay() of the display in use
  bool AutoVrrDisplay() const;
  //! Hades: "Video at its own rate with VRR" (videoscreen.hadesvrrvideomode; off where it cannot be
  //! read)
  KODI::WINDOWING::GBM::VRR_VIDEO::Mode VrrVideoMode() const;
  //! Hades: VRR_VIDEO::VrrInModeSets() of the display in use: Kodi's mode sets leave HDMI VRR to the
  //! driver for it (CHdmiVrrOff::Allowed(), Media VRR in the mode sets of the menus)
  bool VrrVideoInModeSets() const;
  //! Hades: "Video at its own rate with VRR" (VrrVideo.h). What TakeVideoAtOwnRate() decided (any
  //! thread, under m_vrrLock), and the presentation on the thread of the window (PaceVrrVideo(),
  //! VrrVideoFlipped()): the rate, how its time is kept, the times of the flips, and how exact they
  //! came out
  struct VrrWanted
  {
    bool use = false;
    double rate = 0.0;
    float fps = 0.0f;
    int multiple = 0;
    KODI::WINDOWING::GBM::VRR_VIDEO::Pacing pacing = KODI::WINDOWING::GBM::VRR_VIDEO::Pacing::NONE;
    unsigned int mediaTarget = 0;
    double modeRefresh = 0.0; //!< the refresh rate of the mode of the menus, which stays
    int vrrMin = 0; //!< the display's VRR minimum, in Hz (for kodi.log)
  };
  mutable std::mutex m_vrrLock;
  VrrWanted m_vrrWanted;
  std::string m_vrrToldKey;
  //! VRR did not come on in the first second of this video (VRR_VIDEO::CStartCheck): its mode is
  //! chosen as without the setting until the playback ends (under m_vrrLock)
  bool m_vrrRefused = false;
  //! the video was refused only because the mode of the menus was set with HDMI VRR off
  //! (VRR_VIDEO::RefusedForModeSetOnly()): it keeps the mode it got until its playback ends (under
  //! m_vrrLock)
  bool m_vrrHeldForModeSet = false;
  bool m_vrrHeldSawVideo = false; //!< ... and its video has been on its way to the screen since

  //! what became of VRR for the video at its own rate (VRR_VIDEO::Applied), for the player
  //! information; any thread
  std::atomic<int> m_vrrApplied{static_cast<int>(KODI::WINDOWING::GBM::VRR_VIDEO::Applied::NONE)};
  //! ... and the frame rate of the video whose VRR did not come on (VrrVideoRefusedFps())
  std::atomic<double> m_vrrRefusedFps{0.0};
  KODI::WINDOWING::GBM::VRR_VIDEO::CStartCheck m_vrrCheck;
  bool m_vrrCheckRead = false; //!< VRR_ENABLED read back after the commit that asked for it
  bool m_vrrCheckDone = false; //!< the first second judged
  //! since when no video is on its way to the screen (PaceVrrVideo(): ends a refusal)
  std::optional<std::chrono::steady_clock::time_point> m_vrrNoVideoSince;
  std::atomic<bool> m_amdHdr10PlusSlots{false};
  bool m_vrrVideoChoice = false; //!< the output offers VRR: the setting is shown
  bool m_vrrActive = false;
  VrrWanted m_vrrNow;
  KODI::WINDOWING::GBM::VRR_VIDEO::Pacing m_vrrPacing =
      KODI::WINDOWING::GBM::VRR_VIDEO::Pacing::NONE;
  KODI::WINDOWING::GBM::VRR_VIDEO::CSchedule m_vrrSchedule;
  KODI::WINDOWING::GBM::VRR_VIDEO::CIntervals m_vrrRecent;
  KODI::WINDOWING::GBM::VRR_VIDEO::CIntervals m_vrrAll;
  //! the time of the vblank of each flip against the time asked for it (not with Media VRR)
  KODI::WINDOWING::GBM::VRR_VIDEO::CIntervals m_vrrOffsetRecent;
  KODI::WINDOWING::GBM::VRR_VIDEO::CIntervals m_vrrOffsetAll;
  //! Hades: the out-fences of the paced flips (VrrVideoFenced()): the intervals between them against
  //! those asked for; the fence of the last flip, read with the next one (a copy of the commit's
  //! out-fence, -1: none), the time asked for it, and the time and the asked time of the one before
  KODI::WINDOWING::GBM::VRR_VIDEO::CIntervals m_vrrFenceRecent;
  KODI::WINDOWING::GBM::VRR_VIDEO::CIntervals m_vrrFenceAll;
  //! Hades: the rate of the flips by their out-fences (or the vblanks, where no out-fence came), for
  //! the player information (VrrVideoMeasuredHz())
  KODI::WINDOWING::GBM::VRR_VIDEO::CFlipRate m_vrrFlipRate;
  bool m_vrrFlipRateByFences = false; //!< an out-fence measured it: the vblanks are not used
  std::atomic<double> m_vrrMeasuredHz{0.0};
  std::atomic<int> m_vrrMultipleNow{0};
  int m_vrrFencePending = -1;
  int64_t m_vrrFencePendingAsked = 0;
  int64_t m_vrrFenceLastNs = 0;
  int64_t m_vrrFenceLastAsked = 0;
  void VrrVideoFenced(std::optional<int64_t> asked);
  void VrrFenceReset();
  uint64_t m_vrrFlips = 0;
  uint64_t m_vrrLate = 0;
  int64_t m_vrrLastAsked = 0; //!< the time asked of the last flip measured (0: none yet)
  int64_t m_vrrLastNs = 0;
  uint64_t m_vrrLastSeq = 0;
  std::chrono::steady_clock::time_point m_vrrLastLog;
  std::atomic<float> m_vrrRefresh{0.0f};
  std::atomic<int64_t> m_vrrSlotFirst{0};
  std::atomic<double> m_vrrSlotPeriod{0.0};
  //! the time asked of this frame's flip (CLOCK_MONOTONIC ns; 0 with Media VRR), or nothing where
  //! the frame is not paced
  std::optional<int64_t> PaceVrrVideo();
  //! the first second of the video at its own rate judged (CStartCheck), once: VRR that did not come
  //! on makes the mode change to the video's rate
  void JudgeVrrStart(int64_t nowNs);
  void VrrVideoFlipped(std::optional<int64_t> asked);
  void StartVrrVideo(const VrrWanted& wanted);
  void StopVrrVideo(const char* why);
  void LogVrrIntervals(const KODI::WINDOWING::GBM::VRR_VIDEO::CIntervals& intervals,
                       const KODI::WINDOWING::GBM::VRR_VIDEO::CIntervals& offsets,
                       const char* what) const;
  //! Hades: the out-fences of the paced flips against the times asked, for kodi.log
  void LogVrrFences(const KODI::WINDOWING::GBM::VRR_VIDEO::CIntervals& fences,
                    const char* what) const;
  //! NV_VRR_MEDIA in the mode sets that Kodi makes, by the setting (Media VRR of Blackwell)
  void StageVrrMediaMode();
  void StageHdmiVrrOff();
  void HdmiVrrOffCommitted();
  //! Hades: NV_HDMI_FRL_KEEP (FrlKeep.h), as NV_HDMI_VRR_OFF; and the pixel clock of the mode of the
  //! menus (the resolution chosen in Settings), 0 where it is not known, with the mode in words
  void StageFrlKeep();
  void FrlKeepCommitted();
  int64_t MenusClockKHz(std::string& text) const;
  //! Hades: Kodi's limited range made by the driver where the connector has "Broadcast RGB"
  //! (CRgbRange): staged in a commit that allows a mode set (StageRgbRange()), what came of it said
  //! after the commit, with a line of the log for each mode and range (RgbRangeCommitted()), and
  //! read again with each output (ReadRgbRangeOutput())
  std::optional<uint64_t> m_rgbRangeStaged;
  bool m_rgbRangeStagedOfHdr = false; //!< ... for the range of HDR (CRgbRange::InEffect)
  //! what came of Kodi's requests of the range on this output (refusals, Kodi's own "Full")
  CRgbRange::Requests m_rgbRange;
  //! the choice that who compresses the range follows (UseLimitedColor()): the one that the
  //! kernel has (CRgbRange::Settled()); -1 none yet (the choice itself), else a CRgbRange::Choice
  std::atomic<int> m_rgbRangeApplied{-1};
  std::optional<std::pair<CRgbRange::Choice, CRgbRange::HdrChoice>> m_rgbRangeSetting;
  //! the connector has both ranges: the setting of the one of HDR is shown
  bool m_hdrRangeChoice = false;
  std::string m_rgbRangeTold;
  std::string m_rgbRangeDriver;
  void StageRgbRange();
  void RgbRangeCommitted();
  void ReadRgbRangeOutput();
  //! Hades: the content type of the AVI InfoFrame ("content type", ContentType.h): staged in a
  //! commit that changes the mode anyway (StageContentType()), what came of it said after the
  //! commit, a line of kodi.log for each change (ContentTypeCommitted()), read again with each
  //! output (ReadContentTypeOutput()); the value of the transport of native Dolby Vision
  //! (ContentTypeForTransport()) and of its end (HandBackIntents())
  void StageContentType();
  void ContentTypeCommitted();
  void ReadContentTypeOutput();
  CONTENT_TYPE::Choice ContentTypeChoice() const;
  //! the value that the kernel has (as Kodi read or committed it); nothing where not known
  std::optional<CONTENT_TYPE::Type> ContentTypeKernel() const;
  //! the connector has the property: the setting is shown
  bool m_contentTypeChoice = false;
  //! the content types that the display declares (CNC of its HDMI VSDB)
  CONTENT_TYPE::Declared m_contentTypeDeclared;
  //! what Kodi put in the request of the commit (staged, the transport or its end)
  std::optional<CONTENT_TYPE::Type> m_contentTypeAsked;
  //! Kodi's own value on this connector, other than "No Data", where the kernel took it
  std::optional<CONTENT_TYPE::Type> m_contentTypeOwn;
  std::optional<CONTENT_TYPE::Type> m_contentTypeLogged;
  std::string m_contentTypeWaitTold;
  //! Hades: the content type that the transport of native Dolby Vision sets (nullptr: it is not
  //! part of it), noted as Kodi's request (CONTENT_TYPE::ForTransport())
  const char* ContentTypeForTransport(bool lowLatency, bool hdrTunnel);
  //! Kodi's "Colour range" (videoscreen.colorrange of Kodi's b4fd1ce; where the settings do not
  //! have it, its boolean "Use limited colour range (16-235)": Limited or Auto)
  CRgbRange::Choice RangeChoice() const;
  //! Hades: the colour range of HDR (videoscreen.hadeshdrrange), and the choice that holds for what
  //! the request of the next commit signals (CRgbRange::ChoiceNow()), on the thread that commits
  CRgbRange::HdrChoice HdrRangeChoice() const;
  CRgbRange::InEffect RangeChoiceNow(const CRgbRange::Connector& range) const;
  //! Kodi's boolean made the colour range once (CRgbRange::Migrated()), and the colour range shown
  //! in its place (InitWindowSystem())
  void SetUpColourRangeSetting();
  //! \brief Hades: native Dolby Vision output has the output. Its transport is no picture
  //! that the display could take as two eyes: no 3D output is chosen meanwhile.
  virtual bool NativeDVOutputInUse() const { return false; }
  //! \brief Hades: what decides whether a change to res leaves the output as it is
  //! (SetResolutionInPlace()), as far as this window system knows; the GLES context adds what it
  //! knows (AddResolutionInPlaceFacts())
  RESOLUTION_IN_PLACE::Facts ResolutionInPlaceFacts(const RESOLUTION_INFO& res);
  virtual void AddResolutionInPlaceFacts(const RESOLUTION_INFO& /*res*/,
                                         RESOLUTION_IN_PLACE::Facts& /*facts*/)
  {
  }
  //! \brief Hades: the output carries more than Kodi's interface now (a video's plane, HDR
  //! signalling, a change of mode that waits, native Dolby Vision or what is left of it): Kodi does
  //! not move to another output under it (ChangeScreen())
  virtual bool OutputMoveBlocked() const;
  //! \brief Hades: the same, for a move to another output that nothing playing stands in the way of
  //! (ChangeScreen(), MoveForDisplayWatch(); on the thread that draws): HDR10 for the menus, which is the
  //! interface, leaves the output first (Hdr10MenusLeave()), and comes back by itself where it may
  bool OutputMoveBlockedForMove();
  //! \brief Hades: Kodi moved to another output, and its display is another one
  virtual void OnOutputMoved() {}
  //! \brief Hades: the HDMI vendor InfoFrame that the driver has from here to tell the display
  //! that a 3D layout ended (its blob), or 0. Native Dolby Vision output on nvidia-drm, which
  //! uses the same property and takes it only while nothing else has it, may take it from
  //! this one (COutputHandover::TakeOver()).
  uint32_t EndedStereoInfoFrame() const
  {
    return m_stereoInfoFrameEnds ? m_stereoInfoFrame.Get() : 0;
  }
  //! \brief Hades: the window of what was to be set could not be made
  //! \param res what was to be set
  //! \param why for the log
  //! \param[out] plain the resolution in use as the list has it, without a 3D output
  //! \return whether res was a 3D output. That kind is then not chosen again while the eyes
  //!         are drawn split, and the resolution is set once more; the window to make in its
  //!         place is the one of plain.
  bool StereoWindowFailed(const RESOLUTION_INFO& res, const char* why, RESOLUTION_INFO& plain);

  std::unique_ptr<CVideoSync> GetVideoSync(CVideoReferenceClock* clock) override;

  std::shared_ptr<CDRMUtils> m_DRM;
  std::unique_ptr<CGBMUtils> m_GBM;
  std::shared_ptr<CVideoLayerBridge> m_videoLayerBridge;

  //! the display is lost: a change of mode is on, and the resources were told of it (Hades: read
  //! from the thread of the reference clock too, as it registers)
  std::atomic<bool> m_dispReset{false};
  //! Hades: the resources of the display, told of a loss and of its end in pairs, also one that
  //! registers during a loss (CDispResourceList)
  CDispResourceList m_dispResources{m_dispReset};
  //! Hades: SetFullScreen() has told the other subsystems of this change of mode already
  bool m_displayLostSent = false;
  //! Hades: the restoration ends a wait after a video (see the GLES context): FlipDVBridgePage()
  //! queues again, after the output state of before the video, the colorimetry and the HDR
  //! metadata that Kodi asked for last, which the renderer that went cleared meanwhile
  bool m_dvRestoreRequeue = false;
  //! Hades: the signal sent to the display again because somebody asked for it (LinkAgain.h):
  //! LookForLinkAgain() of the GLES context, and FlipDVBridgePage() for how long the output is off
  //! as native output leaves and enters for it
  KODI::WINDOWING::GBM::LINK_AGAIN::CLinkAgain m_linkAgain;
  std::atomic<bool> m_limitedInputPending{false}; //!< see NotifyLimitedInput()
#ifdef HAVE_DVBRIDGE
  //! Looks at the display again (DVNewVideo), every display, as CDisplayLook decides: probed (the
  //! connector: nvidia-drm and i915 read the display's state and EDID again; amdgpu reports
  //! what its hotplug handling found) once a display that offers Dolby Vision has been seen in
  //! this session, after a failure, or after a hot-plug event of the device since the last look;
  //! otherwise by the EDID that the kernel has now, without a probe. Another EDID that can be
  //! read replaces the display information of the Dolby Vision decisions (DVDisplayInfo) and of
  //! HDR (DisplayInfo); none, or one that cannot be read, replaces nothing, and blocks native
  //! output for this video only where the display was probed. A look that reads nothing (the
  //! kernel gives no state of the output) blocks it too, and leaves the hot-plug event unseen.
  //! True when the display is connected again or what native output depends on changed.
  //! \param[out] another the display is connected again or has another EDID, whatever changed
  //!             in it
  bool CheckDisplayChange(bool& another);
  //! Hades: a display with Dolby Vision whose EDID is away (none that can be read, or nothing connected) as a
  //! video starts: what the kernel has is looked at again, without a probe, until the EDID comes back or
  //! EDID_RETURN::MAX_MS runs out, once per absence (EdidReturn.h; DVNewVideo(), VideoPlayer). Where it comes
  //! back, the display is looked at as by CheckDisplayChange(), under m_displayLookLock, and its result returned
  bool AwaitEdidBack(bool& another);
  //! ... a wait ran out, and no EDID was read since (every look that reads one clears it)
  std::atomic<bool> m_edidWaitSpent{false};
  //! Hades: held around CheckDisplayChange(): by DVNewVideo() (VideoPlayer) and by the menus' own look
  //! (DVMenusLookAtDisplay(), render thread); by the look after a hot-plug event
  //! (AdoptDisplayAfterHotplug()); around what AdoptOutput() sets of the display (the thread that
  //! draws); and where AwaitEdidBack() reads the EDID known
  std::mutex m_displayLookLock;
  /*!
   * \brief Hades: what Kodi knows of the display becomes what this EDID says, which can be read
   *        (\p changed): the display information of the decisions of Dolby Vision and of HDR, its
   *        3D, the rank of the output for the display watch, who the display is for the audio
   *        engine (UTILS::CDrivenDisplay), and the notice of an HDMI 1.4 input. The log says what
   *        the display takes now against what was known of it. Under m_displayLookLock.
   * \param when how and when it was read, for the log
   * \return whether what native output depends on changed
   */
  bool AdoptDisplayEdid(const std::vector<uint8_t>& edid,
                        const std::shared_ptr<const UTILS::CDisplayInfo>& changed,
                        const std::string& when);
  /*!
   * \brief Hades: after a hot-plug event of the device in use, another display on the output in
   *        use (another monitor in the same socket, or a TV whose EDID changed): what Kodi knows of
   *        it is of that display from now on (AdoptDisplayEdid()), as the next video would find it
   *        (CheckDisplayChange()), not only from then; and what failed on the display before
   *        counts no more, as then. From RefreshModes(), which probed it. Nothing for the EDID
   *        known, or one that cannot be read (a TV that wakes up).
   */
  void AdoptDisplayAfterHotplug(const std::vector<uint8_t>& edid);
  //! Hades: what failed on the display before counts no more (DVNewVideo(), after another display
  //! was found): HDR over the tunnel, and native Dolby Vision, are tried again
  //! \param video the video they are tried with, for the log ("this video", "the next video")
  void ForgetDisplayFailures(const char* video);
  //! Hades: Dolby Vision for the menus (CWinSystemGbmGLESContext, CDVMenus): ended before the output
  //! changes under them (the display put to sleep, the system woke), on the render thread
  virtual void DVMenusStop(const char* why) {}
  //! Hades: HDR10 for the menus (CWinSystemGbmGLESContext, CHdr10Menus) leaves the output, for a move to another
  //! one (OutputMoveBlockedForMove()), on the render thread
  virtual void Hdr10MenusLeave(const char* why) {}
  //! Hades: the picture is on its way to another display (SwitchDisplay()): the menus take neither
  //! Dolby Vision nor HDR10 nor BT.2020 again until it is over
  bool DisplaySwitching() const { return m_displaySwitch.Active(); }
  //! ... the display is asleep (Hide() until Show()), and when the system last woke
  std::atomic<bool> m_displayAsleep{false};
  std::chrono::steady_clock::time_point m_wokeAt{};
  //! ... the hot-plug events of the device so far; whether the display was looked at since the last one
  //! (m_lookHotplugs), connected and with an EDID that could be read
  unsigned int DVMenusHotplugs() const;
  bool DVMenusDisplayLooked() const;
  //! ... looked at, once settleMs have passed since the last hot-plug event (CheckDisplayChange(), under
  //! m_displayLookLock). Returns whether it was; another: it is connected again or has another EDID
  bool DVMenusLookAtDisplay(int64_t settleMs, bool& another);
  //! Hades: a look at the modes of the display is due (LookAtModes()): HDR10 for the menus, whose composite
  //! stands in its way while they go out (OutputMoveBlocked()), waits for it before it starts
  bool ModesLookDue() const;
  //! The last look at the display found it disconnected.
  bool DisplayDisconnected() const { return m_displayGone.load(); }
  mutable std::mutex m_dvOutputStatusLock;
  mutable std::string m_dvOutputStatus;
  mutable std::string m_dvOutputReason;
  //! Hades: the shape of the EDID last written to the log where native output did not take the
  //! display for it, for a reason of DV_DISPLAY::LogsEdidShape() (CDisplayInfo::EdidShape();
  //! under m_dvOutputStatusLock)
  mutable std::string m_dvEdidShapeLogged;
  //! Hades: the reason code of the failure that disabled native output, from what the driver
  //! said of its refusal (DisableNativeDVOutput()); empty when it said nothing (under
  //! m_dvOutputStatusLock)
  std::string m_dvFailedCode;
  std::string DVFailedCode() const
  {
    std::unique_lock lock(m_dvOutputStatusLock);
    return m_dvFailedCode.empty() ? "failed" : m_dvFailedCode;
  }
  //! Hades: a change of the output that waits for the next one, so that the display changes once
  //! (CModeChangeHold). Only the commits of the ordinary output wait (the GLES context's
  //! PresentRender()); those of native Dolby Vision carry what waits.
  CModeChangeHold m_modeHold;
  //! ... the mode that was on the screen when a START hold began (selected again when another
  //! change of mode drops it)
  const drmModeModeInfo* m_modeHeldFrom = nullptr;
  //! ... the change to res as this window system sees it
  CModeChangeHold::Change ModeChangeOf(const RESOLUTION_INFO& res) const;
  //! Hades: the vendor InfoFrame that the driver has from here has a step to take with the commit of
  //! the 2D mode of res, the eyes not drawn split (STEREO::InfoFrameStepWithPlainMode()); also where
  //! the mode of res is not known
  bool StereoInfoFrameActsWith(const RESOLUTION_INFO& res) const;
  //! Hades: ... as the restoration of native Dolby Vision that state has captured sees it
  //! (DVModeChangeJoins())
  CModeChangeHold::Change DVRestoreChangeOf(const COutputHandover& state,
                                            const RESOLUTION_INFO& res) const;
  //! ... START: res is chosen as SetFullScreen() does, but nothing is committed: the mode goes out
  //! with the next commit, and the other subsystems are told of it then (m_modeAnnounce). False,
  //! with nothing done, where res cannot be chosen (the change is then made as always).
  bool HoldModeChange(RESOLUTION_INFO& res);
  //! ... a frame of the GUI that was drawn while a START hold lasts: shown alone, in the mode on
  //! the screen (CModeChangeHold::GuiGoesOn()). False when it is not (nothing then is committed):
  //! after a refusal, for the rest of that hold
  bool FlipHeldGui();
  bool m_heldGuiFlips = true;
  unsigned int m_heldGuiShown = 0; //!< ... in this hold, for the log

  //! Hades: when the other subsystems are told of a change of mode that was held
  CHeldModeAnnouncement m_modeAnnounce;
  //! ... a commit is about to be made (transport: a frame of native Dolby Vision output): where it
  //! is the one that makes such a change, they are told now that the display is lost, and that it
  //! is back after it (OnLostDevice(), and the delay that the user set, as SetFullScreen())
  void AnnounceHeldModeChange(bool transport);
  //! ... and it was made, or refused by the driver (fellBack: a commit of the ordinary output that
  //! went out as the request before it, see CHeldModeAnnouncement::After())
  void HeldModeChangeCommitted(bool accepted, bool transport, bool fellBack = false);
  //! ... a change of mode is being made: a hold ends with it (a START one gives the mode on the
  //! screen back to the selection, for what follows to compare with). True when it was a STOP
  //! hold: what it held goes out with the commit of this change, which no START hold may then
  //! keep back (the properties that native output captures are those on the screen).
  bool EndModeHoldForModeChange();
  //! ... how the last hold ended, to the log (once)
  void TellModeHoldEnd();
  //! The resolution that Kodi goes back to when a video stops (the GUI resolution, as
  //! CGraphicContext::SetFullScreenVideo() has it), where it goes back to one (not with the refresh
  //! rate adjusted "on start")
  bool ModeAfterVideo(RESOLUTION_INFO& res) const;
  //! The mode of res differs from the mode selected (the one on the screen)
  bool OtherTiming(const RESOLUTION_INFO& res) const;
  //! Hades: ... from the mode on the output (CCommittedMode::Differs()): asked after a new window
  //! may have selected the mode of res already (ModeChangeRestarts())
  bool OtherThanOnOutput(const RESOLUTION_INFO& res) const;
  //! Hades: the mode of res carries the transport of native Dolby Vision, at a rate that the
  //! display takes for it (CDVModeMove)
  bool DVTransportModeOf(const RESOLUTION_INFO& res) const;
  //! Hades: native Dolby Vision brings the link of the connector in use up from scratch
  //! (NVIDIA_DUAL_MODE::LinkFromScratch(), as the kernel has the connector now)
  bool DVLinkFromScratch() const;
  //! Hades: a change of mode to res goes out with the head turned off and on on this connector
  //! (NVIDIA_DUAL_MODE::ModeChangeRestarts(), as the kernel has the connector now)
  bool ModeChangeRestarts(const RESOLUTION_INFO& res) const;
  //! Hades: ... video/dualmoderestart, and the connector is one where it would
  bool ModeFromScratch() const;
  //! Hades: the change of mode that SetFullScreen() selected, committed with the head turned off
  //! and then on again (ModeChangeRestarts())
  void FlipModeFromScratch(const RESOLUTION_INFO& res);
  //! Hades: the output could not be turned on again after it was turned off for a change of mode:
  //! asked to again with later frames (the GLES context, as after a flip that did not come)
  virtual void OutputLeftOff() {}
  //! Hades (3.0): a value of the picture by hand changed (PictureByHand.h, any thread)
  virtual void PictureByHandChanged() {}
  //! A display that offers Dolby Vision was seen in this session (at init, or by a later look): it
  //! is looked at again with each video even while its EDID offers no Dolby Vision (an input
  //! setting, a failed read), so that what it offers again is seen.
  bool m_dvDisplaySeen{false};
  //! The display's EDID could not be read when the current video started (a TV waking up).
  std::atomic<bool> m_dvEdidUnread{false};
  std::mutex m_dvRetryLock; //!< held for every change of the retry state, m_dvDisabled included
  std::atomic<bool> m_dvDisabled{false};
  //! Hades: the limit and the values of the video that the limited HDR10 InfoFrame was told of last
  //! (SetHDR(), videoscreen.hadeshdr10limiton), for the log
  std::array<uint16_t, 4> m_hdrLimitTold{};
  //! Hades: native output is turned off in the settings (videoscreen.hadesdvnative), as read
  //! when the last video started (DVNewVideo()), or when first asked: -1 not read yet
  mutable std::atomic<int> m_dvTurnedOff{-1};
  bool DVTurnedOff() const;
  //! Hades: native output may go out at 1920x1080 on this display: videoscreen.hadesdv1080, and the
  //! Yes of its trial, read as m_dvTurnedOff is: -1 not read yet
  mutable std::atomic<int> m_dvRaster1080On{-1};
  //! Hades: ... and HDR10+ through a DisplayPort connector of i915 or xe: videoscreen.hadeshdr10plusdp
  mutable std::atomic<int> m_hdr10PlusDpOn{-1};
  //! Hades: ... and a 3D film of Dolby Vision profile 20 that plays one view: videoscreen.hadesdvprofile20
  mutable std::atomic<int> m_dvProfile20On{-1};
  //! Hades: ... and native output to this display, whose Dolby Vision block is not known:
  //! videoscreen.hadesdvtrydisplay (DVDisplayInfo())
  mutable std::atomic<int> m_dvDisplayOn{-1};
  //! ... any of them, with its trial while it runs
  bool TriedSettingOn(DV_TRIAL::Way way) const;
  //! ... the setting is turned on after that Yes: no trial (the thread of the GUI)
  bool m_dvTrialAnswered{false};
  void TrySetting(DV_TRIAL::Way way);
  //! ... and after the Yes of a display whose block is not known, a report of it is offered
  void OfferDVDisplayReport(const std::string& heading);
  //! ... and the size that native output was last taken in (BeginDVBridge())
  DVBRIDGE::RasterSize m_dvRaster;
  //! Hades: Dolby Vision Low-Latency is turned on in the settings (videoscreen.hadesdvlowlatency),
  //! read as m_dvTurnedOff is: -1 not read yet
  mutable std::atomic<int> m_dvLowLatencyOn{-1};
  bool DVLowLatencyOn() const;
  //! Hades: ... and also where the display takes Dolby Vision Standard (videoscreen.hadesdvllalways
  //! under it: m_dvLowLatencyOn is 2 then)
  bool DVLowLatencyAlways() const;
  //! Hades: native output is Low-Latency to a display that takes Dolby Vision Standard too, as
  //! videoscreen.hadesdvllalways asks (NativeDVSignal()), where its Low-Latency target can be used
  //! (DVLowLatencyTargetUsable()): else Standard, which the display takes (issue #25)
  bool NativeDVLowLatencyOverStandard() const;
  //! Hades: ... that fall back to Standard was told in the log for this video (DVNewVideo())
  mutable std::atomic<bool> m_dvLlFellBackTold{false};
  //! Hades: the videos started, for what is decided once a video from the settings read with it
  //! (DVNewVideo())
  std::atomic<unsigned int> m_dvVideoGeneration{0};
  //! Hades: whether Dolby Vision Low-Latency can map to the target of this display: the peak and
  //! primaries of its Dolby Vision block, or those set by hand (videoscreen.hadesdvllmanual). The
  //! window system that maps the pictures says (CWinSystemGbmGLESContext); here, yes. A display
  //! that offers Standard too then gets Standard (NativeDVLowLatencyOverStandard()); one that offers
  //! Low-Latency only gets no native output ("lltarget"), and its Dolby Vision plays as on a display
  //! without it (rebuilt as HDR10 where the settings say so), instead of being refused when its
  //! first picture comes (which played its base layer as HDR10, without its enhancement layer).
  virtual bool DVLowLatencyTargetUsable() const { return true; }
  unsigned int DVVideoGeneration() const { return m_dvVideoGeneration.load(); }

  //! Hades: the peak that the display gives in its EDID (its HDR static metadata block), cd/m2; 0
  //! where it gives none (any thread)
  double DisplayHdrPeak() const;
  //! Hades: what the display says in its EDID of YCbCr 4:2:2 and of HDR static metadata with the
  //! EOTF of
  //! the picture (HLG, else PQ); both false where it says nothing (any thread)
  void DisplayTunnelFacts(bool hlg, bool& ycbcr422, bool& hdr) const;
  //! Hades: the HDMI 1.4b signalling is turned on in the settings (videoscreen.hadesdvhdmi14b),
  //! read as m_dvTurnedOff is: -1 not read yet
  mutable std::atomic<int> m_dvHdmi14bOn{-1};
  bool DVHdmi14bOn() const;
  unsigned int m_dvRetryWait{0}; //!< videos still to start before native output is tried again
  unsigned int m_dvRetryBackoff{0}; //!< the wait after the last failure: 1, 2, 4, 8
  //! set at init, then under m_displayLookLock: by the looks at the display and by AdoptOutput()
  std::vector<uint8_t> m_displayEdid;
  //! Hades: the hot-plug events of the device that the last look at the display had heard of
  //! (CDRMDisplayWatch::Hotplugs()); written under m_displayLookLock
  unsigned int m_lookHotplugs{0};
  //! Hades: the EDID with a copy of its block 0 (CDisplayInfo::BaseBlockCopy()) for which the
  //! output was probed again, once (CheckDisplayChange()); only DVNewVideo (VideoPlayer)
  std::vector<uint8_t> m_baseCopyProbedEdid;
  std::atomic<bool> m_displayGone{false};
  //! Counts the changes of what native output depends on in the display information (m_dvInfo)
  std::atomic<unsigned int> m_dvDisplayGeneration{0};
  //! The m_dvDisplayGeneration the Low-Latency notification was shown for, none yet
  std::atomic<unsigned int> m_dvLowLatencyTold{~0u};
  //! Hades: DVLowLatencyOnlyUsed() has told the user, while Kodi runs
  std::atomic<bool> m_dvLowLatencyUsedTold{false};
#endif
  //! Hades: the connector has DVBRIDGE_HDR_YCBCR420 (i915 and amdgpu with the Hades patches), and
  //! the setting for it is shown (SupportsHDRYCbCr420Choice()); read when the output is chosen
  std::atomic<bool> m_hdrYCbCr420Choice{false};
  //! Hades: the connector is driven by nvidia-drm with "max bpc" and NV_OUTPUT_BPC, and the setting
  //! of the depth of HDR is shown (SupportsHDRDepthChoice()); read when the output is chosen
  std::atomic<bool> m_hdrDepthChoice{false};
  //! Hades: counts what may change what the display declares for skins (hades.tv.*): Kodi's
  //! start, each hot-plug event, each new output (PublishDisplayDeclares() compares it)
  std::atomic<unsigned int> m_displayDeclaresGen{1};
  //! Hades: the connector has DVBRIDGE_DV_CONVERTER, and the setting for it is shown
  //! (SupportsDVConverterChoice()); read when the output is chosen (ReadDVConverterOutput())
  std::atomic<bool> m_dvConverterChoice{false};
  //! Hades: the output sends HDR10+ only on request (SupportsHdr10PlusDpChoice()); read with it
  std::atomic<bool> m_hdr10PlusDpChoice{false};
  //! Hades: the output can send Dolby Vision to a display whose block is not known
  //! (SupportsDVTryDisplayChoice()); read when the output is chosen (ReadDVConverterOutput())
  std::atomic<bool> m_dvTryDisplayChoice{false};
  void ReadDVConverterOutput(CDRMConnector& connector);
  //! Hades: the converter behind the output read again (when the output is taken, after each
  //! hot-plug event, around its test): whether the setting for it is shown, who it is, what its
  //! user found of it with this display; said in the log when the output is taken (\p taken) and
  //! when it changed
  void RefreshDVConverter(CDRMConnector& connector, bool taken);
  //! Hades: the display that the tests of a converter are kept by (its EDID) is this one
  void SetDVConverterDisplay(const std::vector<uint8_t>& edid);
  //! (m_dvConverterLock held) what the user found of the converter with the display, which the
  //! policy follows and skins are told: a word of the state, to see whether it changed
  std::string UpdateDVConverterTested();
  //! Hades: who the converter is, and what Automatic does with it, for skins (hades.tv.converter,
  //! hades.tv.converterdv); empty where no converter is behind the output
  std::pair<std::string, std::string> DVConverterSeen() const;
  //! Hades: a trial of a way of sending native output (DVTrial.h): the output it is made on, as the
  //! kernel has it when it starts
  struct DVTrialOutput
  {
    std::shared_ptr<CDRMAtomic> drm;
    std::optional<uint64_t> verdict; //!< DVBRIDGE_DV_CONVERTER
    DV_CONVERTER::Identity converter;
    DV_CONVERTER::TestLink link{};
  };
  DVTrialOutput DVTrialOutputNow();
  //! ... what it says
  struct DVTrialTexts
  {
    std::string what; //!< the way, for the log ("Dolby Vision at 1920x1080")
    std::string heading;
    std::string explain; //!< what will happen, before it starts
    std::string waiting; //!< while the output is set up
    std::string question; //!< does the pattern show? (15 seconds)
  };
  //! ... and the trial itself, on the thread of the GUI; reason: why it did not go out, the code of
  //! the player information
  DV_TRIAL::End RunDVTrial(DV_TRIAL::Way way,
                           const DVTrialOutput& output,
                           const DVTrialTexts& texts,
                           std::string& reason);
  //! ... its answer for the display in use, kept with the profile (DV_TRIAL::Kept); false where it
  //! could not be written
  bool DVTrialKept(DV_TRIAL::Way way) const;
  bool KeepDVTrial(DV_TRIAL::Way way, bool yes);
  //! Hades: a trial notes whether native output went out, and why not (from the publication of the
  //! Dolby Vision page, on the thread that presents), or HDR10+ (HDR10PlusCommitted())
  void NoteDVTrial(bool native, const std::string& reason);
  mutable std::mutex m_dvConverterLock;
  std::optional<uint64_t> m_dvConverterVerdict; //!< DVBRIDGE_DV_CONVERTER as last read
  DV_CONVERTER::Identity m_dvConverterId; //!< DVBRIDGE_DV_CONVERTER_ID as last read
  std::string m_dvConverterDisplay; //!< the display, for the tests (DV_CONVERTER::Kept::display)
  std::vector<DV_CONVERTER::Kept> m_dvConverterKept; //!< the tests that are kept
  bool m_dvConverterKeptRead{false}; //!< ... read from the profile (again with each output)
  DV_CONVERTER::Tested m_dvConverterTested{DV_CONVERTER::Tested::NONE};
  std::string m_dvConverterText; //!< hades.tv.converter
  std::string m_dvConverterUseText; //!< hades.tv.converterdv
  std::string m_dvConverterSaid; //!< the state that the log said last
  uint64_t m_dvConverterChanges{0}; //!< output, converter, display or loss of native video, under the lock
  std::atomic<DV_TRIAL::Way> m_dvTrial{DV_TRIAL::Way::NONE}; //!< the trial that runs
  std::atomic<bool> m_dvTrialNative{false}; //!< ... and native output (or HDR10+) went out
  std::string m_dvTrialReason; //!< ... or why not, last (under m_dvConverterLock)
  //! Hades: the settings of the kernel options of the boot menus (BootOptions.h)
  CBootOptions m_bootOptions;
  //! Hades: videoscreen.hadesdvconverter (DV_CONVERTER::Use), read as m_dvTurnedOff is: -1 not read
  //! yet; it also tells COutputHandover, whose backend follows it
  mutable std::atomic<int> m_dvConverterUse{-1};
  int DVConverterUse() const;
  //! Hades: the depth of the link with HDR10 on in the modes of this display, as its driver said
  //! it (WholeMultiple.h); m_edidHash is the display (its EDID, SetStereoEdid())
  //! Hades: "max bpc" as the connector has it while HDR goes out (QueueLinkDepth(): the choice of the
  //! user, or the depth that Kodi gives HDR), for a question to the driver about HDR while the menus are on
  //! the output, which may hold it at 8; nothing where Kodi does not set it
  std::optional<uint64_t> HdrMaxBpc() const;
  KODI::WINDOWING::WholeMultipleDepthKey HdrDepthKey(uint32_t clock,
                                                    uint32_t hdisplay,
                                                    uint32_t vdisplay,
                                                    uint32_t htotal,
                                                    uint32_t vtotal,
                                                    uint32_t flags) const;
  void RememberHdrDepth(const drmModeModeInfo& mode, unsigned int bpc, const char* how);
  bool HdrDepthRemembered(const drmModeModeInfo& mode) const;
  std::atomic<uint64_t> m_edidHash{0};
  mutable std::mutex m_hdrDepthLock;
  KODI::WINDOWING::WholeMultipleDepthMemory m_hdrDepthMemory;
  //! Hades: the depth of the link to the display (LinkDepth.h): the output, as read when Kodi
  //! takes it (ReadLinkDepthOutput())
  LinkDepthOutput m_linkDepth;
  //! ... an output of amdgpu on a DisplayPort connector with DVBRIDGE_DUAL_MODE: whether a passive
  //! adaptor is behind it is read again with each request (QueueLinkDepth())
  bool m_linkAmdgpuDualMode = false;
  //! Hades: whether the last check of the Dolby Vision output said that the card of this output
  //! changes the pixels of the tunnel, with this kernel and these parameters of its driver
  //! (OutputCheckVerdict.h): kept for the file of the report and the output, as it is asked with
  //! each picture of a Dolby Vision video (SupportsNativeDVOutput())
  bool OutputCheckNotExact(CDRMConnector& connector) const;
  mutable std::mutex m_outputCheckLock;
  mutable std::string m_outputCheckKey;
  mutable bool m_outputCheckNotExact = false;
  mutable int m_outputCheckTold = -1;
  //! Hades: a Dolby Vision video that the last check of the output keeps from native output
  //! (SupportsNativeDVOutput() says so in m_dvCheckRefuses) tells the user, once for each report, in a
  //! notification and in kodi.log: which check, when it was made, what it found, and how it is made
  //! again or cleared (OUTPUT_CHECK::RefusalNotice()), instead of Dolby Vision gone without a word
  //! (issues #271 and #273)
  void TellOutputCheckRefusal();
  mutable std::string m_outputCheckNotice;
  std::string m_outputCheckRefusalTold;
  mutable std::atomic<bool> m_dvCheckRefuses{false};
  //! ... what Kodi asked for "max bpc" last (QueueLinkDepth()): queued again with what a request
  //! that is made again carries (RequeueOutputProperties())
  std::optional<uint64_t> m_linkBpc;
  //! ... the link is held at 8 bits for HDR by the setting "HDR output depth"
  bool m_linkHeldForHdr{false};
  //! ... the next commit is the first one on this output, which sets its head again
  bool m_linkNewOutput{true};
  //! ... a lower depth waits for a request that sets the head again, and the log said so
  bool m_linkWaitTold{false};
  //! ... (2.0) a picture of more than 8 bits stays at 8 bits through a passive dual-mode adaptor of
  //! amdgpu (LinkDepthOutput::deepAt8), and the log said so
  bool m_linkPassiveDeepTold{false};
  //! ... where native Dolby Vision ends with a change of mode, what that mode will carry (the
  //! video that opens in it: SetFullScreen() of the GLES context)
  std::optional<LinkContent> m_linkNextContent;
  //! ... (1.3) what the picture of the video asked for last (QueuePictureLinkDepth()); nothing once
  //! the video goes (a request without a picture)
  std::optional<LinkContent> m_pictureLinkContent;
  //! Hades: the modes (OutputModeKey()) whose deep colour above 340 MHz the display did not lock
  //! onto in this session: 8 bits there (DeepColourLock.h)
  std::set<std::string> m_deepCapped;
  //! Hades: ... a link of deep colour above 340 MHz went out, and the display is looked at a moment
  //! later (CWinSystemGbmGLESContext::LookForDeepLock())
  bool m_deepLockArmed{false};
  std::chrono::steady_clock::time_point m_deepLockAt;
  std::string m_deepLockKey;
  uint64_t m_deepLockBpc{0};
  void ReadLinkDepthOutput(CDRMConnector& connector);
  //! Hades: what a program that had the display before Kodi left on its CRTC (ForeignOutputState.h)
  void ClearForeignOutputState(CDRMAtomic& drm);
  //! The depth of the link for content, added to the request being built where it changes
  //! (LinkDepthFor()); where it goes up in a request that is no modeset, that request becomes one.
  //! with: what the request is, for the log. Nothing while native Dolby Vision has the output (its
  //! transport sets the depth), but with the end of its transport (transportEnds).
  void QueueLinkDepth(LinkContent content,
                      bool setsHead,
                      const char* with,
                      bool transportEnds = false);
  //! ... for what a request of SetHDR() leaves on the output
  void QueuePictureLinkDepth(const VideoPicture* picture,
                             bool hdrSent,
                             bool signalledBefore,
                             bool signalledAfter);
  //! What the output carries now: HDR where HDR metadata is queued, otherwise SDR of the depth of
  //! the window's buffer
  LinkContent CurrentLinkContent() const;
  //! What a change of mode to res will carry (the GLES context: the video that opens and asked
  //! for that mode)
  virtual LinkContent LinkContentOfMode(const RESOLUTION_INFO& /*res*/)
  {
    // (Hades, 1.3: during a video, what its picture asks for: ModeChangeContent())
    return ModeChangeContent(m_pictureLinkContent, CurrentLinkContent());
  }
  //! The window's buffer has more than 8 bits per component (the EGL context)
  virtual bool OutputBufferDeep() const { return false; }
  //! Hades: the resources of the display were told of a loss just now: when it is back, after Kodi's own delay and the
  //! wait of this display (DisplayWait.h)
  void StartDisplayReset();
  /*!
   * \brief Hades: whether the resources of the display are to be told now that it is back. After every frame, from the
   *        thread that draws.
   * \param video the number of the video that plays (CSignalChange)
   */
  bool DisplayResetDue(unsigned int video);
  //! Hades: see LookForWake()
  DRMWAKE::CSleepWatch m_sleepWatch;
  std::unique_ptr<CLibInputHandler> m_libinput;
  //! Follows the displays that are connected after Kodi has started
  std::unique_ptr<CDRMDisplayWatch> m_displayWatch;

private:
  enum class OutputMoved
  {
    MOVED, //!< Kodi shows itself on that output now
    STAYED, //!< it could not: Kodi is on the output it was on
    LOST, //!< neither the move nor the way back was taken: a start of Kodi is all that is left
  };
  /*!
   * \brief Hades: Kodi moves to another output of the device in use while it runs: asked of the
   *        driver first (TestOutputMove()), then made with the resolution that a start would set
   *        there (videoscreen.screenmode), in one commit. Where the driver refuses that commit,
   *        nothing changed on the screen, and Kodi goes back to the output it was on.
   */
  OutputMoved MoveOutputTo(CDRMConnector* target, const char* why);
  /*!
   * \brief Hades: a display was connected to an output of the device in use, and the display watch
   *        takes it while Kodi runs (CDRMDisplayWatch::LiveMover, HowToTake()): MoveOutputTo(), on
   *        the thread that draws, under the conditions of a change of the Monitor setting (the
   *        output carries the interface alone, the display of Kodi is awake, no video plays; music
   *        only where the user said to move), and only where a start would take that very output
   *        with the outputs as the kernel has them now (OutputMoveFor()). Anything else is told in
   *        why, and a start of Kodi takes the display, as it always did.
   * \param output the name of the output, \param asked the user said to move
   */
  DRMLiveMove MoveForDisplayWatch(const std::string& output, bool asked, std::string& why);
  //! Hades: SwitchDisplay() (all of it on the application thread, but for the label)
  void StepDisplaySwitch();
  void DoDisplaySwitch(KODI::WINDOWING::GBM::DISPLAY_SWITCH::Do what);
  void AskDisplaySwitch();
  //! ... the outputs of the graphics card in use, with what is connected to them now, and the one in use
  std::vector<DRMOutput> SwitchOutputs(int& inUse);
  //! ... and the place of the one that the picture would go to; -1: none
  int NextDisplay(std::vector<DRMOutput>& outputs, int& inUse);
  //! ... whether somebody said that the display in use shows Kodi on its output (remember: it is
  //! noted down)
  bool DisplaySeen(bool remember);
  KODI::WINDOWING::GBM::DISPLAY_SWITCH::CDisplaySwitch m_displaySwitch;
  bool m_displaySwitchQueued{false}; //!< a step is posted
  CDRMConnector* m_switchFrom{nullptr};
  CDRMConnector* m_switchTo{nullptr};
  std::string m_switchFromName; //!< for the user
  std::string m_switchToName;
  std::string m_switchAsked; //!< m_monitorSetting on the new display
  std::string m_switchAskedBefore; //!< ... and as it was
  bool m_switchUnanswered{false}; //!< nobody answered the question, or that display went
  KODI::WINDOWING::GBM::DISPLAY_MODES::CDisplayModeMemory m_displaysSeen;
  bool m_displaysSeenRead{false};
  std::mutex m_switchLabelLock;
  std::string m_switchLabel;
  std::chrono::steady_clock::time_point m_switchLabelNext{};
  //! ... what Kodi knows of its output becomes what it knows of this one, as at a start
  //! (InitWindowSystem()): the information of its display, its 3D, its HDR choices; the
  //! colorimetry and the HDR signalling of the interface are queued for it
  void AdoptOutput();
  //! ... the resolutions of that output, and the one of the settings among them, set
  void SetResolutionAfterMove();
  //! Hades: the resolutions made of the modes of the output (UpdateResolutions()), the desktop
  //! resolution the one of that mode where one is given (RefreshModes(): the one a start takes),
  //! else the one of the mode on the screen, as at a start
  void MakeResolutions(const RESOLUTION_INFO* desktop);
  //! Hades: what stands in the way of a look at the modes now (MODELIST::InTheWay()); nullptr:
  //! nothing. \param[out] onlyDialog whether that is a dialog and nothing else
  const char* ModesInTheWay(bool* onlyDialog = nullptr);
  //! Hades: whether the display may still show a dialog that is open, looked at with a probe
  //! (MODELIST::DialogSeen())
  bool DialogStillSeen();
  //! Hades: the hot-plug events of the device in use that the last look at the modes was for, and
  //! the ones that the last look under a dialog was for
  unsigned int m_modesHotplugs{0};
  unsigned int m_modesDialogHotplugs{0};
  //! Hades: the EDID of the display that the resolutions were made with
  std::vector<uint8_t> m_modesEdid;
  //! Hades: an EDID whose modes could not be matched, which the user was told of
  std::vector<uint8_t> m_modesRefusedEdid;
  //! Hades: a look is posted to the application thread (RefreshModes()), and when
  bool m_modesQueued{false};
  std::chrono::steady_clock::time_point m_modesQueuedAt;
  //! Hades: LookAtModes() does not ask again before this, while a look is due
  std::chrono::steady_clock::time_point m_modesNext;
  //! Hades: what a due look waited for, as written last
  std::string m_modesWaitTold;
  //! Hades: whether a look at the display that went is due (MODELIST::LookAgainMs())
  bool GoneLookDue() const;
  //! Hades: the output of a display that went turned off, on a driver that holds its port
  //! (MODELIST::HoldsGonePort()), and the display looked at again
  void ReleaseGoneOutput(const std::string& output);
  //! Hades: ... and on again once a look finds it back (MODELIST::TakesBack())
  void TakeOutputBack(const std::string& output);
  //! Hades: the output is off for a display that went (ReleaseGoneOutput()), the looks taken
  //! since, and when the next one is due (none: only after a hot-plug event)
  bool m_goneReleased{false};
  unsigned int m_goneLooks{0};
  std::optional<std::chrono::steady_clock::time_point> m_goneLookAt;
  std::optional<std::chrono::steady_clock::time_point> m_modesetRefusedAt; //!< Hades: ModesetRefusedAt()
  //! Hades: LookAtLinkStatus(): the commits made for the link, the connector they are for, its
  //! property and the values of Good and Bad (none: it has no such property, nothing is done)
  LINK_STATUS::CRetrain m_linkRetrain;
  uint32_t m_linkConnector{0};
  uint32_t m_linkProperty{0};
  std::optional<LINK_STATUS::Values> m_linkValues;
  //! ... the hot-plug events that it looked after, the change of mode of Kodi's that it saw last,
  //! and when the link is read after it
  unsigned int m_linkHotplugs{0};
  std::optional<std::chrono::steady_clock::time_point> m_linkModesetSeen;
  std::optional<std::chrono::steady_clock::time_point> m_linkModesetLook;
  //! ... the user is asked whether to start Kodi again now, which shows it on that monitor (the
  //! start that takes it, now or later, asks whether to keep it: ArmMonitorConfirm())
  //! \param text the core and the Estuary ids of the question, which takes the monitor as {0}
  //! \return whether the user said yes
  bool AskRestart(const std::string& monitor, uint32_t coreText, uint32_t estuaryText);
  //! ... the value of the Monitor setting as ChangeScreen() was last given it (as the start read it
  //! before): the value before a change. After SwitchDisplay(), the output that it went to.
  std::string m_monitorSetting;
  //! ... the value of the Monitor setting that Kodi shows itself with: the one this start used, or
  //! that of a move made while Kodi runs and kept, or that of a decision on a monitor to be kept
  //! (DRMMonitorConfirm.h). What a change that the next start takes is noted down against.
  std::string m_monitorWorking;
  //! ... the output that Kodi was on before the move that ChangeScreen() made last, while that
  //! change may still be undone (not kept); nullptr otherwise
  CDRMConnector* m_moveUndo{nullptr};

  //! Hades, 3D over HDMI: what the display offers for each of its 2D modes, and what of it
  //! may be used now
  //! \param[out] reason why there is no 3D output at all, when there is none
  //! \param drawing asked by the thread that draws, for a mode that is being set; not: by
  //!        another thread, for the way to draw (GetStereoOutputArrangement())
  bool GetStereoOffers(std::vector<STEREO::Offer>& offers,
                       STEREO::Allowed& allowed,
                       const char*& reason,
                       bool drawing) const;
  //! Hades: whether the driver takes the HDMI vendor InfoFrame of a half layout from Kodi
  //! (nvidia-drm), in every mode or in none of 2160p at 24 to 30 Hz (STEREO::FormatNamed())
  enum class StereoInfoFrame
  {
    NONE,
    NOT_2160P_30HZ,
    ALL_FORMATS,
  };
  //! ... asked of the connector, by the thread that draws only; kept for the others
  StereoInfoFrame LookAtStereoInfoFrame() const;
  mutable std::atomic<StereoInfoFrame> m_stereoInfoFrameTells{StereoInfoFrame::NONE};
  //! Hades: the 2D modes of the display, for the outputs of 3D that are 2D modes (interlaced, side by
  //! side with each eye whole: STEREO::OwnSizeMode(), STEREO::WholeEyesMode()), with what the
  //! whitelist allows; whatever "Switch the display to 3D (HDMI)" says, which is about the 3D modes
  //! \param drawing as for GetStereoOffers()
  bool GetPlainOffers(std::vector<STEREO::Offer>& offers,
                      STEREO::Allowed& allowed,
                      bool drawing) const;
  //! Hades: marks the 2D modes that the whitelist of modes has (STEREO::Offer::whitelisted)
  static void MarkWhitelisted(std::vector<STEREO::Offer>& offers);
  //! Hades: the output of interlaced for a resolution: its 2D mode, or one of the display's own size
  //! (STEREO::OwnSizeMode()); as GetStereoOutputMode()
  bool InterlacedOutputMode(RESOLUTION res, RESOLUTION_INFO& info);
  //! Hades: why a display that takes 3D gets no 3D mode on this DisplayPort output, by what is
  //! behind it (DV_DUAL_MODE::WhyNoStereo()); nothing where that is not the reason
  const char* StereoAdaptorReason() const;
  //! After the commit of a mode: whether the output is in the 3D mode that was asked for, or
  //! has left the one it was in
  void CheckStereoOutput();
  //! A kind of 3D output cannot be used: it is not chosen again while the eyes are drawn
  //! split. The first time, it is told and the resolution is set once more.
  //! \param refused the flag of that kind
  //! \param what its name, for the log
  void RefuseStereoOutput(std::atomic<bool>& refused, const char* what, const std::string& why);
  /*!
   * \brief Before the commit of a mode: the HDMI vendor InfoFrame of a half layout is given to
   *        the driver with that commit, or taken from it
   *
   * nvidia-drm lists no mode for the half layouts and sends the vendor InfoFrame that it is
   * given (NV_HDMI_VSIF_METADATA) in place of its own. Given only with a mode that has no 3D
   * layout (of a frame-packed mode the driver tells the display itself, and what it is given
   * here would go out instead), only while the eyes are drawn split, and never while native
   * Dolby Vision output, which uses the same property, has the output.
   *
   * When the half layout ends, the driver is given the InfoFrame that says "no 3D"
   * (STEREO::NoLayoutInfoFrame()) in its place, and keeps it in the modes that are set later
   * too: until a layout is told again, native Dolby Vision output takes the property, a mode
   * is set for which the driver sends a vendor InfoFrame of its own, or Kodi ends.
   */
  void PrepareStereoInfoFrame(const RESOLUTION_INFO& res);
  //! Hades: the half layout whose HDMI vendor InfoFrame res takes (the display told of it in that
  //! 2D mode), with the eyes drawn as drawn; NONE where it takes none
  //! \param split the eyes are drawn split, and no other way of drawing waits for the next frame
  //! \param plain the mode that is set has no 3D layout
  STEREO::Layout InfoFrameLayoutFor(const RESOLUTION_INFO& res,
                                    RenderStereoMode drawn,
                                    bool split,
                                    bool plain) const;
  //! After that commit: whether the driver took it
  void CheckStereoInfoFrame();
  //! When Kodi ends: what the driver has from here is taken away, by a commit of its own
  void ReleaseStereoInfoFrame();
  //! Before HDR is signalled: the InfoFrame that says "no 3D", where the driver has it from
  //! here, is taken away with the commit that is being made
  void DropEndedStereoInfoFrame();
  //! Tells the log what the 3D output is, when that is something else than it was told last
  void TellStereoOutput(const std::string& status);
  //! (read by other threads: GetStereoOutputArrangement())
  std::atomic<bool> m_stereoRefusedFramePacking{false};
  std::atomic<bool> m_stereoRefusedHalfModes{false};
  std::atomic<bool> m_stereoRefusedInfoFrame{false};
  //! The vendor InfoFrame that the driver has from here, while it has one: the one of a half
  //! layout (m_stereoInfoFrameLayout) or, after it, the one that says "no 3D"
  //! (m_stereoInfoFrameEnds; the layout is then none)
  CDRMPropertyBlob m_stereoInfoFrame;
  STEREO::Layout m_stereoInfoFrameLayout{STEREO::Layout::NONE};
  bool m_stereoInfoFrameEnds{false};
  //! What the commit that is being made gives the driver (no blob: it takes ours from it)
  CDRMPropertyBlob m_stereoInfoFramePending;
  STEREO::Layout m_stereoInfoFrameAsked{STEREO::Layout::NONE};
  bool m_stereoInfoFrameAskedEnds{false};
  //! The driver did not take the InfoFrame that says "no 3D": the one of the half layout is
  //! taken away instead, from then on
  bool m_stereoInfoFrameNoEnd{false};
  bool m_stereoInfoFrameQueued{false}; //!< the commit that is being made changes the property
  int m_stereoInfoFrameTries{0}; //!< times in a row that ours stayed when it was taken away
  STEREO::Layout m_stereoLayout{STEREO::Layout::NONE}; //!< of the mode the output was last seen in
  int m_stereoLeaveTries{0}; //!< times in a row that a 3D mode stayed when a 2D one was set
  std::string m_stereoStatus; //!< see TellStereoOutput()
  std::atomic<bool> m_stereoArrangementTold{false};
  //! Hades: the eyes are drawn one above the other only for frame packing, from a side-by-side
  //! source (GetStereoOutputArrangement()); for ArrangementToChoose()
  std::atomic<bool> m_stereoDrawnForFramePacking{false};
  //! Hades: side by side is asked to go out with each eye whole (SetStereoWholeEyes())
  std::atomic<bool> m_stereoWholeEyes{false};
  //! Hades: the arrangement that the next 3D layout is chosen for (STEREO::ArrangementToChoose())
  STEREO::Arrangement ArrangementToChoose(RenderStereoMode drawn) const;
  //! What the display says of 3D, under m_infoLock (other threads ask): the modes of its
  //! connector as they were when the resolutions were made of them (UpdateResolutions(): the
  //! place of a mode among them is the strId of its resolution), and the 3D part of its
  //! EDID, read when Kodi started on the display and again whenever that EDID is found
  //! changed (CheckDisplayChange(), when a video starts).
  std::vector<STEREO::Mode> m_stereoModes;
  STEREO::Edid3D m_stereoEdid;
  //! \return whether what follows from it (m_stereoDisplay) changed
  bool SetStereoEdid(std::span<const uint8_t> edid);
  //! Whether those say that the display takes stereoscopic 3D (STEREO::TakesStereo())
  std::atomic<bool> m_stereoDisplay{false};

  //! The blob of the HDR metadata queued (SetHDR(): CHDRSignal), kept while its id may be
  //! queued again
  static void ApplyLimitGuiSize(void* userptr);

  KODI::MESSAGING::ThreadMessageCallback m_limitGuiSizeCallback{ApplyLimitGuiSize, this};

  CDRMPropertyBlob m_hdrBlob;
  //! Hades: SupportsLiveHDRMetadata(): no longer once the driver refused another mastering display
  //! that came with a picture, so that the renderer is made for it again, with a modeset
  std::atomic<bool> m_liveHdrMetadata{true};
  //! ... and TakeHDRMetadataKept()
  std::atomic<bool> m_masteringKept{false};
  //! Hades: follow the static metadata of the pictures within one playback configuration. The
  //! active blob stays alive until the kernel confirms the replacement, as in SetHDR().
  struct FrameLight
  {
    KODI::WINDOWING::HDRLight source;
    KODI::WINDOWING::HDRLight sent;
    KODI::WINDOWING::HDRLight pending;
    KODI::WINDOWING::HDRMastering first; //!< the mastering display that the output was set up with
    std::array<uint8_t, CHDROutputRead::BLOB_SIZE> metadata{};
    uint16_t limit{UINT16_MAX};
    uint64_t id{0};
    uint64_t next{0};
    bool deferred{false};
    bool refusalTold{false};
  } m_frameLight;
  //! The values queued last for the Colorspace and HDR_OUTPUT_METADATA of the connector, if any
  std::optional<uint64_t> m_queuedColorspace;
  std::optional<uint64_t> m_queuedHdrMetadata;
  //! The EOTF that the output is asked to signal: the picture's only while its metadata is
  //! queued (GetEotf())
  KODI::UTILS::Eotf m_eotf = KODI::UTILS::Eotf::TRADITIONAL_SDR;
  //! Hades: the reason written last for an HDR picture without HDR signalling
  std::optional<CHDRSignal::Reason> m_hdrTold;
  //! Hades: the EOTF of the blob that the kernel holds, for the labels of what the display is sent
  CHDROutputRead m_outputEotf;
  //! Hades: ... as a number for the player information (HdrNotSentCode()): 0 none, the reason
  //! plus 1, or HDR_NOT_SENT_SETTING
  std::atomic<int> m_hdrNotSent{0};
  static constexpr int HDR_NOT_SENT_SETTING = 100;
  //! Hades: the HDR of the video on the ordinary output, for the questions about the HDMI port of
  //! Intel graphics (CBootOptions::VideoEnded()): since SetHDR() was first given a picture of it
  void HdrFilmEnded();
  HDR_PACKET::Film m_hdrFilm;
  std::optional<std::chrono::steady_clock::time_point> m_hdrFilmSince;
  //! Hades: GetSourceColour()
  mutable std::mutex m_sourceColourLock;
  SourceColour m_sourceColour;
  //! Hades: the state before a change of it that is not known to have gone out (SettleHDR())
  std::optional<CHDRSignal::Before<CDRMPropertyBlob>> m_hdrBefore;
  //! Hades: FillCaptureHdrMetadata(): the HDR static metadata of the picture whose HDR signalling
  //! SetHDR() left on the output (none: none is signalled)
  struct OutputHdrMetadata
  {
    bool hasDisplay = false;
    AVMasteringDisplayMetadata display{};
    bool hasLight = false;
    bool lightRemoved = false; //!< do not fall back to the levels of the first picture
    AVContentLightMetadata light{};
  };
  void NoteOutputHdrMetadata(const VideoPicture* picture, bool sent);
  mutable std::mutex m_outputHdrLock;
  std::optional<OutputHdrMetadata> m_outputHdr;
  //! Hades: the id of the HDR_OUTPUT_METADATA that says SDR (SetSdrSignal()) while it may be
  //! queued or kept by the kernel; 0 once something else has the property for good (SettleHDR())
  uint64_t m_sdrSignalId{0};
  //! ... and why it was not sent, told once until it is
  std::string m_sdrSignalTold;
  //! Hades: ... and the end of the HDR signalling, followed until the kernel has it, and asked for
  //! again where the driver refused it (CHDRSignal::EndRetry, AskHDREndAgain())
  CHDRSignal::EndRetry m_hdrEndRetry;
  bool m_hdrEndAgain = false; //!< SetHDR() is the request that asks for the end again
  //! Hades: HDR10+ (SetHDR10Plus()): what is queued, and the blobs of the last payloads, kept
  //! while a request that falls back may still name them
  CHDR10PlusOutput m_hdr10Plus;
  //! Hades: the AVI InfoFrame names the mode by its CTA VIC since HDR10+ went out at it
  //! (HDR10PlusStartMidVideo())
  CCtaVicKept m_ctaVicKept;
  std::array<CDRMPropertyBlob, 4> m_hdr10PlusBlobs;
  std::size_t m_hdr10PlusNextBlob = 0;
  unsigned int m_hdr10PlusTold = 0; //!< HDR10PlusTold bits written in this video
  bool m_hdr10PlusInVideo = false; //!< Hades: HDR10PlusInVideo()
  int m_hdr10PlusVersion = -1; //!< Hades: ... and the application version of those metadata
  //! Hades: HDR10+ starts again for a video (SetHDR()): what is queued is taken away
  void ResetHDR10Plus();
  //! ... a commit was made (FlipPage())
  void HDR10PlusCommitted();
  KODI::UTILS::Colorimetry m_colorimetry = KODI::UTILS::Colorimetry::DEFAULT;

  //! The display information from its EDID at Kodi's start, as in Kodi: HDR and colorimetry
  //! decisions. Hades: replaced, with the one of the Dolby Vision decisions, when a video starts
  //! and the display has another EDID that can be read (CheckDisplayChange(); never by none, or
  //! by one that cannot be read). Read through DisplayInfo(), from any thread.
  std::shared_ptr<const UTILS::CDisplayInfo> DisplayInfo() const;
  //! The display information for the Dolby Vision decisions: the one of Kodi's start, replaced when
  //! a video starts and the display's EDID changed (CheckDisplayChange). Read through
  //! DVDisplayInfo(), from any thread. Hades: that is the one of m_dvTried for a display whose block
  //! is not known, while its user tries it and once they saw it (TriedSettingOn()).
  std::shared_ptr<const UTILS::CDisplayInfo> DVDisplayInfo() const;
  mutable std::mutex m_infoLock;
  mutable std::shared_ptr<const UTILS::CDisplayInfo> m_info;
  mutable std::shared_ptr<const UTILS::CDisplayInfo> m_dvInfo;
  mutable std::shared_ptr<const UTILS::CDisplayInfo> m_dvTried;
  mutable std::shared_ptr<const UTILS::CDisplayInfo> m_dvTriedOf; //!< the m_dvInfo it is made of
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
