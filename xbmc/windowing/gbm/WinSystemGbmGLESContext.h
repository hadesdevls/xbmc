/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AddonDraw.h" // (Hades)
#include "FlipStallRecovery.h"
#include "HDR10TunnelGuard.h"
#include "HotplugRelink.h"
#include "StereoRowInterleave.h" // (Hades)
#include "WinSystemGbmEGLContext.h"
#include "cores/VideoPlayer/VideoRenderers/FrameBufferObject.h"
#include "rendering/gles/RenderSystemGLES.h"
#include "utils/EGLUtils.h"
#include "utils/PlaybackSummary.h"
#include "utils/PlayerInfoPublishing.h"
#include "utils/SdrWide.h"
#include "utils/StartBadges.h"
#include "utils/Stereo3DVideo.h"

#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>
#ifdef HAVE_DVBRIDGE
#include "DVAhead.h"
#include "DisplayLut.h"
#include "DisplayLutLoader.h"
#include "PictureByHandKodi.h"
#include "DVConvertStep.h"
#include "DVEngineSettings.h"
#include "DVGuiLevel.h"
#include "DVGuiReuse.h"
#include "DVGuiStep.h"
#include "DVHdr10PlusFill.h"
#include "DVMenus.h"
#include "DVMenusKeep.h"
#include "DVSdrSelection.h"
#include "Hdr10Menus.h"
#include "SdrAsHdr10.h"
#include "DVModeMove.h"
#include "DVPathChoice.h"
#include "DVPlusClock.h"
#include "DVPresentStall.h"
#include "DVRefusedRun.h"
#include "DVRepeatKeep.h"
#include "DVStartSignal.h"
#include "DVStepDown.h"
#include "cores/VideoPlayer/VideoRenderers/ChromaStepDown.h"
#include "GPUClockRaise.h"
#include "GpuDisjoint.h"
#include "DVVerify.h"
#include "NativeFit.h"
#include "HDR10Adapt.h"
#include "MeasuredLatency.h"
#include "PresentLag.h"
#include "RefreshGrid.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/VideoRenderers/DVBridgeGLES.h"
#include "cores/VideoPlayer/VideoRenderers/HadesScopesFrames.h"
#include "cores/VideoPlayer/VideoRenderers/HadesScopesRoom.h"
#include "cores/VideoPlayer/VideoRenderers/PictureExtras.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "cores/VideoPlayer/DVDDemuxers/DoviL1Seen.h"
#include "cores/VideoPlayer/VideoRenderers/UpscalerChoice.h"
#include "drm/DVBridgeLink.h"
#include "drm/OutputHandover.h"
#include "measure/Picture.h"
#include "dvbridge_film_black.h"
#include "dvbridge_scene_map.h"
#include "settings/HadesProfiles.h"
#include "utils/DVBridgeDiagnosticState.h"
#include "utils/HadesPlayerInfo.h"
#include "utils/PlaybackMode.h"

#include <deque>
// (Hades: level 5 offsets that say bars where the picture has content)
#include "dvbridge_l5check.h"
#include "dvbridge_tiles.h"

extern "C"
{
#include "dvbridge_gl_part.h"
#include "dvbridge_guimask.h"
}
// (Hades: HDR10 measured as Dolby Vision, dvbridge_measure.h and dvbridge_measured.h)
struct dvbridge_measure;
struct dvbridge_measured;
// (Hades: Dolby Vision sent as HDR10+, dvbridge_dvplus.h and dvbridge_dvplus_gl.h)
struct dvbridge_dvplus;
struct dvbridge_dvplus_gl;
struct dvbridge_dvplus_picture;
struct dvbridge_dvplus_stats;
namespace HADES_SCOPES
{
struct OutputSource;
}
#endif

class CGuiCompositeShaderGLES;

class CVaapiProxy;

namespace AE::GPUHOLD
{
class CAsyncHold;
}

namespace KODI
{
namespace UTILS::PLAYERINFO
{
struct PictureProcessing;
}

namespace WINDOWING
{
namespace GBM
{
namespace GPUSENSORS
{
class CSampler;
}
namespace GPUPOWER
{
class CGPUPowerProfile;
}
namespace OUTPUT_SAID
{
class CHold;
class CMoments;
class CReader;
struct Said;
}

class CWinSystemGbmGLESContext : public CWinSystemGbmEGLContext, public CRenderSystemGLES
{
public:
  CWinSystemGbmGLESContext();
  // Hades: defined where GPUSENSORS::CSampler and GPUPOWER::CGPUPowerProfile are whole
  // (GPUSensors.h and GPUPowerProfile.h are not for every includer)
  ~CWinSystemGbmGLESContext() override;

  static void Register();
  using CWinSystemGbm::Register;
  static std::unique_ptr<CWinSystemBase> CreateWinSystem();

  // Implementation of CWinSystemBase via CWinSystemGbm
  CRenderSystemBase* GetRenderSystem() override { return this; }
  bool InitWindowSystem() override;
  bool SetFullScreen(bool fullScreen, RESOLUTION_INFO& res, bool blankOtherDisplays) override;
  //! Hades: ... and not where native Dolby Vision output has a change of its own that goes with the
  //! next change of mode (SetFullScreen())
  bool SetStereoModeInPlace(RESOLUTION_INFO& res) override;
  void PresentRender(bool rendered, bool videoLayer) override;
  //! Hades: the frame is drawn into the buffer that is free for it, where the frames go into
  //! buffers of Kodi's own (BindOwnBack())
  bool BeginRender() override;

  // GUI compositing for HDR
  bool SetGuiCompositing(int colorTransfer) override;
  int GetOutputCodeBits() const override;
  bool BeginGuiComposite(bool guiWillRender) override;
  void EndGuiComposite() override;
  void CompositeGui() override;
  bool GuiPassUncomposited() const override;
#ifdef HAVE_DVBRIDGE
  // (Hades: HDR10 for the menus, CHdr10Menus: the HDR signalling and the colorimetry of a video take the output
  // from them, end them, or, at the video's end, give it back to them: Hdr10MenusVideoStarts(),
  // Hdr10MenusAfterVideo())
  bool SetHDR(const VideoPicture* videoPicture) override;
  void SetColorimetry(const VideoPicture* videoPicture) override;
#endif
#ifdef HAVE_DVBRIDGE
  // (Hades: not while native Dolby Vision has the output)
  bool VideoLayerInEachEye() const override { return !m_outputHandover.HoldsOutput(); }
#endif
  // (Hades: the composite into SDR of BT.2020 or DCI-P3 is none of HDR: IsGuiComposite(), IsSdrWide())
  bool IsHdrComposite() const override { return m_guiCompositing && !m_compositeSdrWide; }
  bool IsGuiComposite() const override { return m_guiCompositing; }
  //! Hades: what an add-on draws (a visualisation, a screensaver) while the GUI is drawn into the FBO
  //! of the composite reaches that FBO, and counts as GUI drawn (KODI::WINDOWING::GBM::CAddonDraw)
  void CaptureStateBlock() override;
  void ApplyStateBlock() override;
  std::string SetSdrWide(const VideoPicture* picture,
                         int container = 1,
                         bool mapped = false) override;
  int SdrMappedContainer(std::string* why, bool stereo = false) const override;
  int SdrVideoContainer(std::string* why) const override;
  //! Hades: the choice for 3D video (videoscreen.hades3dcolour) as it was when the video started
  //! (KODI::UTILS::STEREO3D), and the setting now (Stereo3DChoiceSetting())
  KODI::UTILS::STEREO3D::Choice Stereo3DChoice() const;
  static int Stereo3DChoiceSetting();
  //! Hades: what Check this setup found of HDR in 3D on this display, as it was when the video
  //! started (KODI::UTILS::STEREO3D::HdrIn3D), and whether an HDR 3D video goes out as SDR by the
  //! choice for 3D video and that (AsSdr())
  KODI::UTILS::STEREO3D::HdrIn3D Stereo3DHdr() const;
  bool Stereo3DAsSdr() const;
  bool IsSdrWide() const override { return m_guiCompositing && m_compositeSdrWide; }
  bool GuiPassReusable() const override;
  bool GuiPassSkipped() const override { return m_guiReusing; }
  bool FrameShown(bool rendered) const override
  {
    return CDVGuiReuse::CountsAsFrame(rendered, m_guiReusing);
  }
#ifdef HAVE_DVBRIDGE
  //! Hades: for the notice of the playback mode (AnnouncePlaybackMode())
  void PlaybackAVStarted() override { m_playbackStarts.fetch_add(1, std::memory_order_relaxed); }
#endif
  void PlayerInfoOpens() override;
  //! Hades: the video was drawn by RenderEx() in this frame (CRenderManager::Render()): the GUI
  //! pass is what draws a disc menu without a picture, and what updates an unconfigured renderer
  void NoteVideoDrawnInRenderEx() { m_guiVideoNow = true; }
#ifdef HAVE_DVBRIDGE
  static bool DVBridgeRequested(const VideoPicture* picture);
  //! Whether the configured video renderer draws its pictures natively; set before its output
  //! transition. Only then does the output use the 8-bit transport format.
  void SetDVBridgeRendererNative(bool native) { m_dvRendererNative = native; }
  //! Hades: an SDR video that goes out in Dolby Vision with the menus (videoscreen.hadesdvsdrvideo,
  //! CDVMenus::CarriesSdr()): whether this picture would, as things are now (any thread: the renderer asks it
  //! as it is configured, and for each picture, ConfigChanged())
  bool SdrInDVMenus(const VideoPicture& picture) const;
  DVBRIDGE::SdrAction SdrPanelAction(unsigned int video) const { return m_sdrSelection.Offered(video); }
  bool RequestSdrAction(unsigned int video, DVBRIDGE::SdrAction action);
  void PrepareSdrAction(const VideoPicture& picture);
  void OfferSdrAction(const VideoPicture& picture, bool carried);
  //! ... the renderer configured now draws it under their GUI (into the framebuffer of
  //! BeginDVMenusSdrVideo()): told before its output transition, which takes it or ends them
  void AskDVMenusSdr(bool asked) { m_dvMenusSdrAsked = asked; }
  //! ... they carry the video of the renderer (its output transition took it)
  bool DVMenusCarrySdr() const { return m_dvMenusSdr; }
  //! ... its pictures are drawn into a framebuffer of 10 bits a component under their GUI, made at the size of
  //! the window and cleared once in each pass of the GUI: false where they do not carry it, and nothing bound
  bool BeginDVMenusSdrVideo();
  void EndDVMenusSdrVideo();
  /*!
   * Hades: an SDR video sent in HDR10 (videoscreen.hadessdrashdr10, off by default; CSdrAsHdr10): whether this
   * picture is to be, decided once a video (any thread: the renderer asks it as it is configured, with the rate of
   * the video, and for each picture, ConfigChanged()). Its renderer then sets the output up for the picture of
   * SdrAsHdr10Picture(), as for an HDR10 video, and starts it (SdrAsHdr10Begin(), with the GUI composited into PQ):
   * false where the output or the GPU does not take it, and it goes out in SDR (SdrAsHdr10Failed()). Its pictures are
   * drawn between BeginSdrAsHdr10Video() and EndSdrAsHdr10Video(), as those of BeginDVMenusSdrVideo() are, and
   * converted into the framebuffer bound before as they end.
   */
  bool SdrAsHdr10Wanted(const VideoPicture& picture, float fps);
  void SdrAsHdr10Picture(const VideoPicture& picture, VideoPicture& output);
  bool SdrAsHdr10Begin(const VideoPicture& picture, float fps);
  void SdrAsHdr10Failed(const char* why);
  bool BeginSdrAsHdr10Video();
  void EndSdrAsHdr10Video();
  //! Hades: the picture asks for native Dolby Vision output and the output takes it, but a view
  //! setting of the user (zoom, stretch, shift) keeps it on the ordinary output: said in the
  //! player information. Set by the renderer on every pass, cleared first thing when it goes.
  void SetDVBridgeViewKeepsOrdinary(bool keeps) { m_dvViewKeepsOrdinary = keeps; }
  //! Hades: ... or the window split between the eyes keeps it there
  //! (KODI::UTILS::STEREO3D::NativeOutputTakes()), as the view settings do above
  void SetDVBridgeSplitKeepsOrdinary(bool keeps) { m_dvSplitKeepsOrdinary = keeps; }
  //! Restorations of the ordinary output that succeeded only on a later retry, over the output
  //! state of a renderer configured meanwhile: such a renderer is configured again.
  unsigned int DVOutputRestores() const { return m_dvOutputRestores; }
  //! \param hdr10Tunnel Hades: the output is the tunnel of HDR over YCbCr 4:2:2 at 12 bits, not
  //! Dolby Vision
  //! \param guiTransfer ... and the transfer that the GUI is composited for (the picture's: PQ or
  //! HLG; 0: PQ)
  bool BeginDVBridge(bool hdr10Tunnel = false, int guiTransfer = 0);
  //! Hades: the Dolby Vision signal that native output holds the output in (Standard, Low-Latency,
  //! the HDMI 1.4b signalling) is the one that a video that starts now goes out in (NativeDVSignal(),
  //! whose settings are read again as each video starts); true where nothing is held, and for HDR
  //! over the tunnel, which is none of them
  bool HeldSignalIsNow() const;
  //! Hades: this picture goes out over the tunnel of HDR (HDR10Tunnel.h): decided from the setting,
  //! the
  //! driver, the display, the picture, the mode and what the ordinary output would send. Any
  //! thread; the
  //! verdict is told in the log when it changes.
  bool Hdr10TunnelWanted(const VideoPicture& picture);
  bool Hdr10TunnelOwnsOutput() const override;
  //! Hades (2.0): HDR is dithered by Kodi into the 8 bits that an Intel link carries of it
  //! (LinkDither.h), as decided with the last frame; the renderer asks it with each picture
  bool LinkDitherTo8() const { return m_linkDither; }
  //! Hades: draw a picture of HDR as it is into the tunnel (1 drawn, -1 not: Kodi shows nothing of
  //! it)
  int RenderHdr10Tunnel(const CDVBridgeGLES::Layer& layer,
                        const dvbridge_plain& plain,
                        const CRect& source,
                        const CRect& dest,
                        unsigned int serial);
  //! Only submit metadata with a packed tunnel picture ready for presentation.
  void SetHDRFrame(const KODI::WINDOWING::HDRFrame& frame) override;
  void SetHDR10Plus(const std::optional<std::array<uint8_t, 27>>& payload) override;
  //! Hades: the reason code of the player information for the last BeginDVBridge() that was
  //! rejected, where it has one of its own ("capture": the output state could not be captured,
  //! COutputHandover::TakeOverFailure() says why in the log); "" otherwise
  const char* DVBeginRejectedCode() const { return m_dvBeginCode; }
  void SetDVBridgeOverlays(bool visible) { m_dvOverlays = visible; }
  //! Hades: the debug information of the player is over the picture (CDVGuiReuse::Facts::overlays)
  void SetGuiPassDebug(bool on) { m_guiPassDebug = on; }
  bool DVBridgeCaptured() const { return m_outputHandover.HoldsOutput(); }
  //! (not while the restoration waits for the change of mode after a video: no frame is there)
  bool HasCaptureFramebuffer() const override
  {
    return m_outputHandover.HoldsOutput() && !m_dvEndDeferred && !m_dvHandOver && !m_dvStartWaits;
  }
  unsigned int GetCaptureFramebuffer(int& width, int& height) override;
  //! Hades (3.0.1): where the video analyser reads the picture of this frame of native Dolby Vision, or of HDR over the
  //! tunnel, whose region it has set (render thread; dvbridge_render_sent()). \return false where there is nothing to
  //! read, or the output is not width x height
  bool SentPicture(HADES_SCOPES::OutputSource& out, int width, int height) const;
  //! Hades: with native Dolby Vision, the metadata of the picture of that framebuffer: the one
  //! composed as the RPU says (its source display and its L6), or in Low-Latency the one mapped to
  //! the display (its peak); HDR over the tunnel and the ordinary output: the window system's
  bool FillCaptureHdrMetadata(KODI::RENDERING::CAPTURE::CaptureResult& result) override;
  //! Route the HDR overlays that Kodi draws right after the video into the Dolby Vision PQ
  //! picture. Returns false (nothing changed) when there is no such picture this frame.
  bool BeginDVBridgeHDROverlays();
  //! \param drawn Hades: the rectangle that bounds what was drawn (x1, y1, x2, y2 in screen
  //!        coordinates), none: nothing (CRenderer::RenderHDROverlays())
  void EndDVBridgeHDROverlays(const std::optional<std::array<float, 4>>& drawn);
  //! Hades: the subtitles of the frame presented, for the level 5 block of native Dolby Vision: the
  //! rectangle that bounds them (x1, y1, x2, y2 in screen coordinates; none: no subtitle drawn), and
  //! which subtitles are on (0: none), so that a bar that they keep coming over stays in the area
  //! sent (issue #40, CDVBridgeGLES::SetSubtitles())
  void SetDVBridgeSubtitles(const std::optional<std::array<float, 4>>& drawn, unsigned int stream);
  //! \param serial tells the picture from every other one (CPictureBuffer::doviSerial, never 0;
  //!        0: not known): a picture that is on the screen and would be drawn again the same way
  //!        is kept there (KeepDVBridgeFrame())
  //! \param layerNotDecoded the picture has an enhancement picture that was not decoded, its RPU
  //!        saying that the layer carries no residual (VideoPicture::doviLayerNotDecoded)
  //! \param measured (Hades) the picture is of HDR10 measured as Dolby Vision
  //!        (CDVDStreamInfo::doviMeasured): its metadata are made now (DVMeasuredMetadata())
  //! \param hdr10Plus (Hades) what the picture is, of HDR10+ sent as Dolby Vision
  //!        (VideoPicture::doviHdr10Plus; 0: not that): its level 1 block is measured now where its
  //!        scene has no HDR10+ statistics of its own (DVHdr10PlusMetadata())
  bool RenderDVBridge(const CDVBridgeGLES::Layer& layer, const AVFrame* enhancement,
                       CDVMetadataBuffer metadata,
                       dvbridge_geometry geometry,
                       unsigned int serial = 0,
                       bool layerNotDecoded = false,
                       bool measuredPicture = false,
                       unsigned int hdr10Plus = 0);
  //! Hades: HDR10 measured as Dolby Vision: a picture queued for presentation is measured on the
  //! GPU ahead of it (render thread; only while native output is on). false: not measured.
  bool DVMeasurePicture(const CDVBridgeGLES::Layer& layer);
  //! \param tellModeset (Hades) the other subsystems are told of the modeset that leaving the
  //!        transport is (not while the window or the window system goes)
  //! \param withMode (Hades) the restoration goes out with the mode that the caller selected, in
  //!        one commit (SetFullScreen(); FlipDVBridgePage()), and that change tells of itself
  bool EndDVBridge(bool tellModeset = true, bool withMode = false);
  //! Hades: the end of native Dolby Vision output when its video stops (renderer teardown). Where
  //! Kodi then sets another mode of the size of the window (DVEndWaitsForMode(): with every
  //! backend), the ordinary output waits for that change of mode, DV_END_WAIT at most, with the
  //! last frame on the display, and comes back with it in one commit (SetFullScreen());
  //! otherwise EndDVBridge(). (Hades: also another mode of another size where every change of mode
  //! goes out with the head turned off and on: then after its window, RestoreDVInNewWindow())
  bool EndDVBridgeAfterVideo();
  //! Hades: native Dolby Vision left with the change of mode to res after its new window was made,
  //! in the commits that turn the head off with that mode and on again
  //! (CModeChangeHold::DVRestoreInNewWindow()); then on its own, in that mode. False when neither
  //! went through: the restoration is tried again once a second.
  bool RestoreDVInNewWindow(const RESOLUTION_INFO& res);
  //! Hades: the renderer of a video was configured (RenderManager, render thread): a change of
  //! mode that waits for the output of that video goes out with the next commit (CModeChangeHold)
  void VideoOutputConfigured();
  //! Hades: a restoration still to be made needs the window: made before it goes
  bool DestroyWindow() override;
  //! Hades: a Dolby Vision picture that is not sent natively can be reconstructed and sent as
  //! HDR10 in this video: Kodi's own HDR output is on and takes HDR10 (by what Kodi read of the
  //! display when it started, as for any HDR10 video), as it was when the video started, and
  //! nothing has failed (any thread)
  bool SupportsDVConversion() const
  {
    return m_dvConvertDisplay && !m_dvConvertDisabled && !m_dvConvertHdr10Refused;
  }
  //! Hades: ... or mapped to SDR, where that output takes no HDR10 (an SDR display or the panel of
  //! a laptop, a TV without HDR, or Kodi's HDR output turned off), as it was when the video
  //! started, and nothing has failed (any thread): DVBRIDGE::ConversionTarget::SDR
  //! (Hades: or where the output did not take HDR10 for a picture rebuilt for it in this video,
  //! RefuseDVConversionHdr10(): then it is rebuilt for SDR, which goes out, from there on)
  bool SupportsDVConversionToSdr() const
  {
    return (m_dvConvertSdr || m_dvConvertHdr10Refused) && !m_dvConvertDisabled;
  }
  //! Hades: the output did not take HDR10 for a picture rebuilt for it in this video
  bool DVConversionHdr10Refused() const { return m_dvConvertHdr10Refused; }
  //! Hades: a picture that is not reconstructed (HDR10, HLG) can be mapped to SDR by the bridge in
  //! this video: the output takes no HDR, as it was when the video started, and nothing has failed
  //! (any thread): DVBRIDGE::PlainMappingEligible()
  bool SupportsPlainMapping() const { return m_dvConvertSdr && !m_plainDisabled; }
  /*!
   * \brief Hades: this picture goes out as SDR on an output that would send it with HDR
   *        signalling, because the user chose so (videoscreen.hadeshdrassdr: "Play HDR videos as
   *        SDR"; DVBRIDGE::HdrAsSdrFor()), with the setting as it was when the video started
   *        (DVConversionNewVideo(): never where Kodi's HDR output is off or the display takes no
   *        HDR, which send it as SDR anyway). Said once a video in the log. Any thread.
   */
  bool HdrAsSdr(const VideoPicture& picture) const;
  //! Hades: a picture of a 3D video (its views side by side or one above the other) drawn by the bridge a view at
  //! a time (KODI::UTILS::STEREO3D::BridgeTakes(); noPicture: its base layer is no picture by itself), where each
  //! view (viewWidth x viewHeight) fits and can be copied out (any thread)
  bool StereoBridgeTakes(bool noPicture, int viewWidth, int viewHeight) const;
  bool StereoPictureTaken(const VideoPicture& picture, bool noPicture) const;
  bool RebuildsDolbyVisionIn3D() const override;
  //! Hades: what a 3D video goes out as, for the player information (hades.out.stereo3d: "hdr10", "hlg",
  //! "sdr709", "sdr2020", "sdrp3", or empty; hades.out.stereo3dby: "chosen", "notpossible", or empty, Automatic)
  void NoteStereoVideo(const char* signal, const char* by);
  //! Hades: ... and it can be mapped to SDR by the bridge in this video, as on an output that takes
  //! no HDR (SupportsPlainMapping()): OpenGL ES 3, and the mapping has not failed (any thread)
  bool PlainMappingChosen(const VideoPicture& picture) const;
  //! Hades: "As SDR" can be chosen for an HDR video in this video (DVBRIDGE::OutputChoice::SDR,
  //! VideoPicture::hdrAsSdrChosen): the output would send its HDR (Kodi's HDR output is on and the
  //! display takes HDR, as it was when the video started); elsewhere every HDR video goes out as SDR
  //! anyway. Any thread.
  bool HdrAsSdrChoosable() const { return m_hdrOutputOn.load(std::memory_order_relaxed); }
  //! Hades: ... and a Dolby Vision picture can be reconstructed and mapped to SDR for that choice
  //! (DVBRIDGE::ConversionTarget::SDR on an output that takes HDR): OpenGL ES 3, and nothing has
  //! failed (any thread)
  bool DVConversionToSdrChosen() const;
  //! Hades: the setting HdrAsSdr() decides by in this video (DVBRIDGE::HdrAsSdr), and whether a
  //! picture of it was sent as SDR so (for the player information); any thread
  int HdrAsSdrSetting() const { return m_hdrAsSdr.load(std::memory_order_relaxed); }
  bool HdrAsSdrApplied() const { return m_hdrAsSdrTold.load(std::memory_order_relaxed); }
  //! Hades: an HDR10 or HDR10+ picture that is not reconstructed is adapted to the display in this
  //! video (videoscreen.hadeshdr10adapt, HDR10_ADAPT::Decide()): decided with the first picture
  //! asked of a video, as the settings and the display were then; not after a failure (render
  //! thread: DVBRIDGE::WantsHdr10Adapt())
  bool Hdr10AdaptWanted(const VideoPicture& picture);
  //! Hades: ... and the mapping it is drawn with, taken where the renderer is configured for it, as
  //! TakeDVConversionMapping() takes the others (render thread)
  dvbridge_hdr10_mapping TakeHdr10AdaptMapping(const VideoPicture& picture);
  //! For the renderer's tone curve line, on the drawing thread. Ordinary output has queued the
  //! picture's packet. The tunnel queues after the swap, so report its last accepted frame.
  bool Hdr10PlusInfoFrameQueued() const
  {
    return Hdr10TunnelOwnsOutput() ? HDR10PlusSent().has_value() : HDR10PlusQueued();
  }
  /*!
   * \brief Hades: reconstruct a Dolby Vision picture and draw it in the window, for output as
   *        HDR10 (render thread, with the window as the framebuffer in use)
   * \param source the part of the picture that Kodi shows
   * \param dest where Kodi shows it; cut to the window, and to whole pixels
   * \param serial of the picture (CDVBridgeGLES::PrepareConversion())
   * \param layerNotDecoded VideoPicture::doviLayerNotDecoded (RenderDVBridge())
   * \param epoch Hades: VideoPicture::doviSourceEpoch, the run of the stream the picture is of
   * \param showsBase Hades: where this picture cannot be reconstructed, the caller shows its base
   *        layer (DVBRIDGE::ConversionShowsBase()); then the last one reconstructed stands in for
   *        it only in the same run of the stream (DVBRIDGE::ConversionRepeats())
   * \param timed the picture has a timestamp of its own for HDR10+ measurements
   * \return 1: this picture; 0: it could not be reconstructed, and the one before it is in its
   *         place; -1: nothing was drawn; Hades: DVBRIDGE::CONVERSION_NOT_ASKED (-2): nothing was to
   *         be drawn into the window (a capture's framebuffer, no part of the picture in the window)
   */
  int RenderDVConversion(const CDVBridgeGLES::Layer& layer,
                         const AVFrame* enhancement,
                         const CDVMetadataBuffer& metadata,
                         const CRect& source,
                         const CRect& dest,
                         unsigned int serial,
                         bool layerNotDecoded = false,
                         uintptr_t epoch = 0,
                         bool showsBase = false,
                         bool timed = false);
  /*!
   * \brief Hades: map a picture that is not reconstructed (HDR10, HLG) to SDR and draw it in the
   *        window (render thread, with the window as the framebuffer in use), with the mapping
   *        taken when the renderer was configured (TakeDVConversionMapping(..., plain))
   * \param plain the colour of the picture (dvbridge_render_plain())
   * \return 1: this picture; 0: it could not be mapped, and the one before it is in its place;
   *         -1: nothing was drawn (the caller draws it its own way)
   *         -2: nothing was to be drawn into the window (DVBRIDGE::CONVERSION_NOT_ASKED)
   */
  int RenderPlainMapping(const CDVBridgeGLES::Layer& layer,
                         const dvbridge_plain& plain,
                         const CRect& source,
                         const CRect& dest,
                         unsigned int serial);
  //! Hades: the video analyser closed: the pictures that the bridges drew aside for it are let go (render
  //! thread: HADES_SCOPES::TapAside())
  void ScopesAsideRelease();
  /*!
   * \brief Hades: the bridge that draws the pictures of the mapping taken last is set up now, where
   *        the renderer is configured for them (render thread), rather than by the first of them:
   *        the gamut mapping table of the mapping is then made ahead, on a thread of its own, while
   *        the output changes mode and the first picture is decoded, and the first picture that is
   *        mapped does not wait while it is made (dvbridge_render_gamut_ahead(), issue #3)
   * \param dolbyVision for pictures of Dolby Vision that are reconstructed (RenderDVConversion()),
   *        else for pictures that are not (RenderPlainMapping()): the bridge is set up as the first
   *        of them sets it up
   */
  void DVConversionAhead(bool dolbyVision);
  /*!
   * \brief Hades: the upscaler of the video (videoplayer.hadesupscaler*, UpscalerChoice.h,
   *        dvbridge_upscale.h), told by its renderer when it is configured (render thread). Said
   *        once a video in the log where a setting asks for one.
   * \param method what the bridge draws its pictures with: those it draws as they are
   *        (RenderUpscaled()) and those it maps (RenderPlainMapping()); OFF where it draws neither, and
   *        then every picture is drawn as before
   * \param asked what the settings give the picture (OFF: nothing is said)
   * \param why where it is not used, why (nullptr: not known)
   */
  void TakeUpscaler(int method,
                    int asked,
                    KODI::UPSCALER::From from,
                    const VideoPicture& picture,
                    bool upscaled,
                    bool mapped,
                    const char* why,
                    bool dolbyVision = false,
                    bool native = false);
  /*!
   * \brief Hades: draw a picture as it is (an SDR one, or an HDR one that goes out as HDR), with the
   *        upscaler, in the window (render thread, with the window as the framebuffer in use): as
   *        RenderPlainMapping(), with no mapping
   * \return 1: this picture; 0: it could not be drawn, and the one before it is in its place;
   *         -1: nothing was drawn (the caller draws it its own way)
   *         -2: nothing was to be drawn into the window (DVBRIDGE::CONVERSION_NOT_ASKED)
   */
  //! \param bands puts in the layer the planes with the bands of an 8-bit picture smoothed, where it can
  //!        (PictureExtras.h), once a picture; its GPU time counts with the picture's. Empty: the planes as they are
  int RenderUpscaled(const CDVBridgeGLES::Layer& layer,
                     const dvbridge_plain& plain,
                     const CRect& source,
                     const CRect& dest,
                     unsigned int serial,
                     const std::function<void(CDVBridgeGLES::Layer&)>& bands = {});
  /*!
   * \brief Hades: what the pictures that the conversion bridge draws are given besides (PictureExtras.h): their
   *        sharpness, 0 to 1, and whether the edges of their chroma are cleaned (but for Dolby Vision, whose chroma its
   *        specification scales up), asked for by the renderer with each of them, before it is drawn (render thread).
   *        Never for native Dolby Vision nor for HDR over the tunnel, which this bridge does not draw.
   */
  void PictureSharpness(float strength, bool chromaEdges)
  {
    m_bridgeSharpness = strength;
    m_bridgeChromaEdges = chromaEdges;
  }
  //! Hades: ... what the pictures of the video are drawn with now, for the player information
  void PictureExtrasTold(const KODI::PICTURE_EXTRAS::Told& told) { m_pictureTold = told; }
  //! Hades: ... the renderer is configured: what was taken back is tried again
  void PictureExtrasStart();
  //! Hades (3.0): whether the picture has the colour that the user gave the film (LutFor()), and that this GPU does not
  //! keep up with it: the picture goes without it for the rest of the video (render thread)
  bool HandColour() const { return m_handChain.part[DVBRIDGE_LUT_PART_COLOUR] != nullptr; }
  void HandColourTooSlow();
  /*!
   * \brief Hades: whether something of the picture that would go down, for the graphics do not keep up, waits: a
   * higher clock of the GPU goes first where it may help (GPUPOWER::CGPUPowerProfile::Waits(): amdgpu alone)
   * \param from what measured the pictures \param down it would go down now \param behind they did not keep up
   * \param late the part of them that were late \param gpuMs the GPU time of each, 0: not known
   */
  KODI::CLOCK_FIRST::Answer ClockFirst(
      GPUPOWER::PaceReport::From from, bool down, bool behind, double late, double gpuMs);
  //! ... for what is measured by the windows of CHROMA::CStepDown (AskBefore())
  KODI::CHROMA::CStepDown::Ask ClockBefore(GPUPOWER::PaceReport::From from);
  //! Hades: ... whether it was taken back, where the graphics did not keep up with the pictures of the bridge
  bool PictureExtraOut(KODI::PICTURE_EXTRAS::Extra extra) const { return m_bridgeExtras.Out(extra); }
  //! Hades: ... whether an SDR picture leaves an Intel pipe at 8 bits, which drops what the window has between them
  //! (LinkDither.h; asked once a second: render thread)
  bool SdrLinkDropsTo8();
  //! Hades: the upscaler failed, or was too slow on this GPU: not used again in this video, said in
  //! the log (and on the screen, where it was too slow); any thread
  void DisableUpscaler(const char* reason, bool tellOnScreen = false);
  //! Hades: ... not in this video (any thread)
  bool UpscalerUsable() const { return !m_upscaleDisabled.load(std::memory_order_relaxed); }
  //! The renderer discarded its picture and packet together. Render thread only.
  void DiscardConvertedPicture();
  //! The renderer fell back to Kodi for the current picture.
  void ClearConversionInfo()
  {
    m_conversionCopied = false;
    m_dvConvertShown = {};
  }
  //! White (cd/m2) and display gamma of the current SDR conversion, if any. Render thread only.
  std::optional<std::pair<float, float>> DrawnSdrTarget() const;
  //! Hades (V11): the upscaler of a video of native Dolby Vision (TakeUpscaler() with native) on the native
  //! bridge, or none; one that cannot be loaded is turned off for the video. The method on the bridge
  //! (0: none). Render thread.
  int NativeUpscaler();
  //! Hades: Dolby Vision rebuilt as HDR10 or SDR is composed by the composer of ETSI GS CCM 001, as
  //! the settings say now (a bridge made now takes them): the upscaler's shaders can read its luma
  //! composed (any thread)
  bool ConversionComposesCCM() const;
  /*!
   * \brief Hades: the last steps of the colour of a picture that goes out as output (render thread), kept until it is
   *        asked again: the 3D LUT of the display (DisplayLut.h, videoscreen.hadeslut3d*), of its kind and chosen for the
   *        display in use, read from its file (once, and again where the file or its range changes) and checked against
   *        what the picture goes out as; and (3.0) the rest of the picture by hand (PictureByHandKodi.h): the film's own
   *        colour, the fine adjustment of the display and its greys. nullptr where none is to be applied, and the reason
   *        kept for the player information and kodi.log (LutDrawn()).
   *        Asked by the bridges, by Kodi's own renderer (CLinuxRendererGLES) for what it draws into the window, and by
   *        the renderers of the DRM PRIME decoder, which apply none (Output::PRIME)
   * \param sdrOutput the gamut of an SDR output (the container of HDR mapped to SDR, or of Kodi's SDR in BT.2020;
   *        BT.709 for any other SDR)
   * \param video the video that the picture is of (VideoPicture::doviVideo), for the values of its profile; 0: that of now
   */
  const dvbridge_lut_chain* LutFor(DISPLAY_LUT::Output output,
                                   DISPLAY_LUT::Gamut sdrOutput = DISPLAY_LUT::GAMUT_BT709,
                                   unsigned int video = 0);
  /*!
   * \brief Hades (3.0): a display is being measured with a colour meter (measure/Picture.h): what is given is drawn in
   *        place of the video, which is black, and of every correction and colour that LutFor() would give; and HDR10 is
   *        adapted to the display, which is where Hades corrects it. nullptr: no longer (any thread). No setting changes:
   *        whatever happens to this program, the picture is the one of before
   */
  void Measure(std::shared_ptr<const MEASURE::Picture> picture);
  //! ... what became of it (any thread)
  struct Measured
  {
    unsigned int number = 0; //!< the Picture::number of the one in the last frame that was presented
    bool failed = false; //!< this GPU could not draw it
    //! NONE: the video goes out in a way that Hades corrects, of its kind; else why the picture is not drawn
    DISPLAY_LUT::Reason why = DISPLAY_LUT::Reason::NONE;
  };
  Measured MeasuredNow() const;
  //! Hades (3.0): the adjustment of the display for SDR is the one of what goes out now (else, the one for HDR)
  bool OutputTakesSdrAdjustment() const;
  //! Hades: an SDR picture is being drawn into the framebuffer that is converted into HDR (HDR10, or Dolby Vision with
  //! the menus)
  bool SdrPictureInHdr() const { return m_dvMenusSdrBound; }
  //! Hades: whether the GPU lost its time (GL_GPU_DISJOINT_EXT) since this reader of GPU times last asked: the state
  //! is read once a frame and told to every reader (CGpuDisjoint), Kodi's renderer among them; render thread
  bool GpuDisjointLost(CGpuDisjoint::Reader& reader);
  //! Hades: ... a reader that has just made its timers
  void GpuDisjointJoin(CGpuDisjoint::Reader& reader) const { m_gpuDisjoint.Join(reader); }
  //! Hades: the bits of the GPU's timestamps (GL_QUERY_COUNTER_BITS_EXT of GL_TIMESTAMP_EXT), asked once; 0: its timer
  //! queries give no time, or it has no GL_EXT_disjoint_timer_query (render thread)
  int GpuTimestampBits();
  //! Hades: ... why the GPU's pictures are not timed, for the log
  std::string GpuTimerAbsence();
  //! Hades: Kodi's renderer drew a picture into this pass whose refresh is counted for the step-down of its chroma, on
  //! a GPU without a timer (KODI::CHROMA::CStepDown::Measure::MISSED_REFRESHES); tag: the level it was drawn at
  //! (render thread)
  void KodiPictureDrawn(int tag) { m_kodiFlipDrawn = tag; }
  //! Hades: ... whether the commits that carried those pictures came with their refresh, since the last call
  //! (CFlipChain: the flips read from their out-fences)
  std::vector<KODI::CHROMA::CFlipChain::Outcome> KodiFlipsTake();
  //! Hades: ... whether the flips of the commits can be read at all (an out-fence of each commit)
  bool KodiFlipsKnown() const;
  //! Hades: ... after the picture is drawn (drawn: a picture went out): whether the renderer applied the LUT, and whether
  //! it failed on this GPU; said in kodi.log, and on the screen where a LUT that is chosen cannot be applied (a file
  //! that cannot be read, a LUT made for another kind of picture, a GPU that cannot draw it), once each. pending: the
  //! renderer is still putting its table on the GPU (Kodi's own renderer, a part in each frame): loading, not a failure
  void LutDrawn(bool drawn, bool applied, bool failed, bool pending = false);
  //! Hades: ... to compare: the left half of the pictures goes without it for this long, and then all of them have it
  //! again (any thread)
  void ShowLutHalf(std::chrono::milliseconds lasts);
  bool LutHalf() const;
  //! Hades: ... what became of it in the video that plays (any thread). made: a renderer has decided
  struct LutTold
  {
    bool made = false;
    DISPLAY_LUT::Kind kind = DISPLAY_LUT::Kind::SDR;
    DISPLAY_LUT::Reason why = DISPLAY_LUT::Reason::NONE;
    std::string path;
    std::string detail; //!< OTHER_KIND, UNREADABLE, GPU_FAILED: why, in English
  };
  LutTold LutNow() const;
  //! Hades (3.0): ... and what became of each part of the picture by hand (PictureByHand.h), in the order of BY_HAND::Part
  //! (any thread); of a video that plays, or with none what is set
  struct HandTold
  {
    BY_HAND::State state = BY_HAND::State::CENTRE;
    std::string detail; //!< NOT_USABLE: why, in English
  };
  std::array<HandTold, BY_HAND::PARTS> HandNow() const;
  //! Hades: DVBRIDGE::PictureByHandRefused()
  std::optional<uint32_t> PictureByHandRefused() const;
  /*!
   * \brief Hades (3.0): the tone curve of the picture that plays, in numbers, for whoever sets it by hand: the light that
   *        each grey of the film has on the display, cd/m2 (the thread that draws the pictures)
   */
  struct HandCurves
  {
    dvbridge_curve of{}; //!< the display, and the scene of that picture
    dvbridge_shape shape{}; //!< what is in the first line: a page that moves a curve knows which one it has already
    std::vector<float> now; //!< with what is set, and with what is tried
    std::vector<float> automatic; //!< without the shape and the curve by hand
    std::vector<float> other; //!< as in a film of another peak
    std::vector<std::vector<float>> profiles; //!< with what each of them sets of the mapping; empty: it cannot be worked out
  };
  //! What the curve had of the last picture that was mapped, once (HADES_SCOPES::CLastPictures); none: none is mapped
  std::optional<HADES_SCOPES::CurveLight> LightOfCurve();
  //! \param film the greys; \param ofPeak 0, or the other peak; none: Hades maps no picture now
  std::optional<HandCurves> HandLines(const std::vector<float>& film, float ofPeak,
                                      const std::vector<KODI::SETTINGS::PROFILES::Profile>& profiles) const;
  //! Hades (3.0): a film of native Dolby Vision made smaller for the shape of the user's screen did not play smoothly in the
  //! video that plays: it stays where it comes until the next one (any thread)
  bool DVSmallerNotSmooth() const { return m_dvSmaller.NotSmooth(); }
  //! Hades: HDR10 mapped by its own scene, measured (videoscreen.hadeshdr10scenes,
  //! dvbridge_scene_map.h), as the setting was when the video started (any thread)
  bool SceneMappingWanted() const { return m_sceneWanted.load(std::memory_order_relaxed); }
  //! Hades: the trades of the mapping of a plain HDR10 picture that the user asked for, none of them the most
  //! faithful (videoscreen.hadeshdr10brightness, videoscreen.hadeshdr10highlights), as the settings were when the
  //! video started, into a mapping (any thread)
  void SceneTrades(dvbridge_hdr10_mapping& mapping, unsigned int video, bool* profiled = nullptr) const;
  //! Hades: ... and the share of the brightest places of each picture that its measurement leaves out
  //! (videoscreen.hadeshdr10specks; 0: none)
  float SceneLeaveOut() const;
  //! Hades: ... a picture queued for presentation measured ahead of it (render thread)
  void SceneMeasurePicture(const CDVBridgeGLES::Layer& layer);
  //! Hades: ... and, as it is presented, its scene into plain.scene (render thread): nothing where
  //! nothing is measured yet, and the picture is mapped by its static metadata
  void SceneOf(const CDVBridgeGLES::Layer& layer, dvbridge_plain& plain);
  //! Hades (3.0): the peak of an HDR10 film that the user typed (videoscreen.hadesfilmpeak), instead of the one that its
  //! static metadata say, before SceneOf() (render thread); nothing where none is typed
  void FilmPeakInto(unsigned int video, dvbridge_plain& plain);
  //! No renderer draws that way any more: what it took is given back (render thread)
  void EndDVConversion();
  //! It failed: not used again in this video (any thread). Hades: where the base layer of the stream
  //! is no picture by itself, it is kept and the video stops (DVBRIDGE::ConversionGivenUpOf()),
  //! saying why (cause)
  void DisableDVConversion(const char* reason, DVBRIDGE::ConversionGiveUpCause cause);
  //! Hades: what the last picture that RenderDVConversion() did not draw rebuilt ran into, for the
  //! line of kodi.log where it is given up (render thread)
  std::string DVConversionWhy() const { return m_dvConvertWhy; }
  //! Hades: ... that happened in this video (DVBRIDGE::ConversionWithheld())
  bool DVConversionWithheld() const { return m_dvConvertWithheld; }
  //! Hades: the output did not take HDR10 for a picture rebuilt for it: the pictures that follow are
  //! rebuilt for SDR where that can be done (OpenGL ES 3; the decoder decides it for its stream,
  //! DVBRIDGE::ConversionTargetOf()), and the conversion is given up only where it cannot (any
  //! thread). Never back to HDR10 in this video, but with a choice of the user.
  void RefuseDVConversionHdr10(const char* reason);
  //! Hades: the mapping of pictures that are not reconstructed failed: not used again in this video
  void DisablePlainMapping(const char* reason);
  //! A new video starts (VideoPlayer, after DVNewVideo() has looked at the display)
  void DVConversionNewVideo();
  //! Hades: the user chose another output for the video that plays (DVBRIDGE::SetOutputChoice(),
  //! any thread): whether a picture rebuilt for output as HDR10 goes out as HDR10 or as HDR10+ is
  //! decided again, with the next one (DVConversionHDR10Plus())
  //! (Hades: and what failed in this video is tried again with that choice: the reconstruction, the
  //! mapping of pictures that are not reconstructed, and HDR10 for a picture rebuilt for it)
  void DVConversionChoiceChanged();
  /*!
   * \brief Hades: Dolby Vision sent as HDR10+ (videoscreen.hadesdvashdr10plus, dvbridge_dvplus.h):
   *        the HDR10+ InfoFrame that goes out with the frame of a picture rebuilt for output as
   *        HDR10, decided after the copy and before its measurement (render thread)
   *
   * The samples of each picture are taken on the GPU once it is drawn (RenderDVConversion()) and
   * read back without waiting; the metadata of a frame are those of the pictures of its scene
   * measured by then, the scenes being those of the stream's Dolby Vision metadata. Nothing where
   * none is sent: the setting is off (Hades: and the user did not choose "Dolby Vision as HDR10+"
   * for the video), the user chose "Dolby Vision as HDR10" for it, the display does not declare
   * HDR10+ or its driver cannot send it, the picture is mapped to the display (all of it:
   * DVBRIDGE::RebuiltHdr10PlusOf()), the picture has no time, or nothing of the video is measured
   * yet; the frame then goes out as HDR10.
   * \param pts the time of the picture (VideoPicture::doviPts)
   * \param metadata its Dolby Vision metadata, which give its scene
   */
  std::optional<std::array<uint8_t, 27>> DVConversionHDR10Plus(double pts,
                                                              const CDVMetadataBuffer& metadata);
  //! Hades: Dolby Vision may go out as HDR10+ in a video that starts now: the setting is on and the
  //! display takes HDR10+ (any thread): DVBRIDGE::ConversionEligibleForHDR10Plus()
  bool DVPlusPossible() const;
  //! Hades: whether a picture of the conversion bridge may be made as the pixels of the window, or drawn at once into it
  //! (DVConversionWay.h): not a view of a 3D picture nor one moved into the other eye, and with the same bytes
  bool ConversionOfWindow(const CDVBridgeGLES::Layer& layer,
                          const dvbridge_view& view,
                          int shiftX,
                          int shiftY) const;
  //! Hades: whether the pictures of Dolby Vision rebuilt go out, or will, with HDR10+ measured from them
  bool DVPlusMeasures() const;
  //! Hades: HDR10+ metadata can be sent to this display (its block, and the connector's HDR10PLUS_VSIF:
  //! HDR10PlusOutputVersion()), whatever the settings say; for a video with both Dolby Vision and HDR10+
  //! (DVBRIDGE::DualHdr10PlusFound())
  bool HDR10PlusSendable() const { return HDR10PlusOutputVersion() >= 0; }
  /*!
   * \brief Hades: the mapping to the display of the pictures reconstructed for output as HDR10,
   *        as the settings say now, for a renderer that is configured for them (render thread)
   *
   * Taken when the renderer is configured, so that what the output is told of the picture
   * (CDVBridgeGLES::ConversionOutput()) and how it is drawn (RenderDVConversion()) are the same
   * until the renderer is configured again. Off where the settings say so or give values that
   * cannot be used.
   * \param picture gives the gamut of the mastering display, when its HDR10 metadata has one
   * \param sdr Hades: for an output that takes no HDR10 (VideoPicture::doviConvertSdr): then always
   *        mapped, to its SDR signal (dvbridge_sdr_mapping()), whatever the settings of the
   *        mapping to an HDR10 display say
   */
  //! \param plain Hades: for a picture that is not reconstructed (RenderPlainMapping()), with sdr
  //! \param libplaceboKnee Hades: to SDR, with the BT.2390 curve of libplacebo's knee (the tone
  //!        mapping method of the video is VS_TONEMAPMETHOD_BT2390_LIBPLACEBO)
  //! \param sdrContainer Hades: to SDR, the container of the SDR output (SdrMappedContainer(): 1 BT.2020,
  //!        2 DCI-P3 (D65)); 0, BT.709
  dvbridge_hdr10_mapping TakeDVConversionMapping(const VideoPicture& picture,
                                                 bool sdr = false,
                                                 bool plain = false,
                                                 bool libplaceboKnee = false,
                                                 int sdrContainer = 0);
  /*!
   * \brief Hades: the mapping of Dolby Vision Low-Latency to the display (NativeDVLowLatency()), taken
   * when a renderer that draws natively is configured: the BT.2390 curve guided by each scene's level 1
   * metadata, to the peak and the primaries of the display's Dolby VSVDB (white D65), the colours of
   * the source within the gamut of its mastering display where the picture's HDR10 metadata gives it.
   * Off (enabled false) without a display whose block gives a target that can be used. Used by the
   * native output that starts after it (BeginDVBridge()).
   */
  dvbridge_hdr10_mapping TakeDVLowLatencyMapping(const VideoPicture& picture);
  //! Hades: native output started with the HDMI 1.4b signalling
  //! (COutputHandover::HeldHdmi14b()): the log says what goes out, and which setting to turn off
  //! where the TV shows wrong colours
  void TellHdmi14bStart() const;
  //! Outcome of one Dolby Vision frame; enough failures in a row fall back to the ordinary output.
  //! pts identifies the picture (DVD_NOPTS_VALUE if unknown): one drawn again counts once
  //! \param refused (Hades) not shown because the driver refused its commit (DVFlip::rejected)
  void DVBridgeFrameShown(bool shown,
                          double pts,
                          unsigned int tunnelSerial = 0,
                          bool refused = false);
  //! The renderer was flushed (seek, stream change); counted in the DV statistics. Main thread.
  void DVBridgeFlushed()
  {
    if (m_dvSignalling)
      m_dvStats.flushes++;
  }
  //! Queued pictures were discarded (every seek, stream change and decoder reset); counted in
  //! the DV statistics, and the fidelity step-down leaves out the frames around it. Called from the
  //! video player thread.
  void DVBridgeDiscarded()
  {
    m_dvDiscards.fetch_add(1, std::memory_order_relaxed);
    m_dvStepSeeks.fetch_add(1, std::memory_order_relaxed);
  }
  //! Hades: a picture of the base layer could not be imported for the GPU (with VAAPI, its surface
  //! not exported or its textures not made: CVaapiTexturePool::Get()), and is not drawn; counted
  //! in the DV statistics, since kodi.log folds the repeated warning into "Skipped N duplicate
  //! messages". Any thread.
  void DVBaseImportFailed() { m_dvBaseImportFailures.fetch_add(1, std::memory_order_relaxed); }
  //! Hades: the render manager chose a frame for the screen, whose time by the player's clock is
  //! dueNs (steady clock, CPresentLag). Main thread, before the pass that presents it.
  //! Hades: ... and soundNs, when its sound is played (the clock with its adjustment to the
  //! refreshes, as the audio engine takes it, less how far ahead of it the engine measured the
  //! sound; 0: not known): the A/V offset of the frame (m_dvAv, m_videoAv)
  //! Hades: ... and modelNs, when it is played by Kodi's display latency alone, as the window
  //! system tells it (GetFrameLatencyAdjustment()): without the sound's own offset, the latency
  //! tweak, the audio offset and the measured correction (without the clock sync of the render
  //! manager, the time of the choice and that latency after it: CMeasuredLatency)
  //! Hades: ... and settings, the audio offset and the video latency of advancedsettings.xml in
  //! effect for the frame (CPresentLag::AvSettings), told with the A/V offset
  void VideoFrameChosen(int64_t dueNs,
                        int64_t soundNs = 0,
                        int64_t modelNs = 0,
                        const CPresentLag::AvSettings& settings = {})
  {
    m_lagChosenSoundNs = soundNs;
    m_lagChosenModelNs = modelNs;
    m_lagChosenAudioOffsetMs = settings.audioOffsetMs;
    m_lagChosenLatencyMs = settings.latencyMs;
    m_lagChosenNs = dueNs;
    m_lagChosenSerial++;
  }
  //! Hades: how much later than Kodi's display latency says (with GetFrameLatencyAdjustment())
  //! the render manager chooses the frames, in ms: with its clock sync on, as many whole refresh
  //! periods as were measured with this GPU, driver and build, display mode and way of presenting
  //! (CMeasuredLatency, CLatencyMemory), unless "Picture in step with its sound" is off; without
  //! the clock sync, half a period less (CMeasuredLatency::Later()). Nothing where nothing was
  //! measured. Told in the log once a video, and when it changes. Main thread.
  double MeasuredLatencyMs(bool clockSync);
  //! Hades (3.0.1): when the output refreshed last, where it is known (RefreshGrid.h). Any thread
  std::optional<CRefreshGrid::Refresh> LastRefresh() const;
  /*!
   * \brief Hades: the render manager chose a picture of a video that plays at its own speed: how
   * many it skipped for it, and how many wait after it. Where the drawing does not keep up and the
   * clock of the GPU is low, it is raised for that video if it helps (GPUPOWER::CClockRaise).
   */
  void VideoPictureChosen(int skipped, int waiting);
  //! ... the queue was emptied (a seek), or the video ended
  void VideoPicturesFlushed() { m_paceWindow.Restart(); }
  void VideoPicturesEnded();
  //! The display latency that Kodi takes now, in ms (as CRenderManager::PrepareNextRender())
  double LagLatencyMs();
  //! Hades: the render manager configured a stream (newVideo) or flushed for a seek: what was
  //! measured of the display latency until now is kept, and taken from here on, as the setting
  //! "Picture in step with its sound" is then (never in the middle of what plays). Main thread.
  void VideoLatencyCommit(bool newVideo);
  //! Hades: the frame that the render manager chose last is the first after a seek asked for at
  //! askedNs (steady clock, CSeekTrace): the statistics of native output leave out what the seek
  //! left before it (the gap, a late presentation, the time between flips) and the time of its flip
  //! against the player's clock, which has just started again. Main thread, before the pass that
  //! presents it.
  void VideoSeekShown(int64_t askedNs) { m_seekShownNs = askedNs > 0 ? askedNs : 1; }
  bool SetVideoOutput(const VideoPicture* picture) override;
  bool DestroyWindowSystem() override;
  //! A frame that is presented a frame ahead (see CDVAhead) is on the screen one refresh period
  //! later than one that is not, drawn at the same moment. Hades: the ordinary output of Kodi
  //! flips a frame two periods after it was chosen, a frame ahead too, and one presented the way
  //! that waits one period after: the render manager chooses the latter one period later than its
  //! latency says (DVFrameLatencyAdjustmentMs()), and what is seen against what is heard is the
  //! same in all three.
  float GetFrameLatencyAdjustment() override
  {
    return m_dvAheadLatencyMs.load(std::memory_order_relaxed);
  }
  void FinishDVBridgeRendering() override;
  void WaitDVBridgeFlip() override;
#else
  bool DestroyWindowSystem() override;
#endif

protected:
  void SetVSyncImpl(bool enable) override {}
  void PresentRenderImpl(bool rendered) override {};
  bool CreateContext() override;
  //! The GL objects of the GUI composite (FBO, shader and LUTs, tile mask) are deleted with the
  //! context they were made in current, before the window system takes it down
  void ReleaseGuiComposite();
  //! Hades: ... and, where the output is kept, what a change of mode does besides it: the
  //! conversion of the pictures begins again, and the renderer is reset
  bool SetResolutionInPlace(RESOLUTION_INFO& res) override;
  void AddResolutionInPlaceFacts(const RESOLUTION_INFO& res,
                                 RESOLUTION_IN_PLACE::Facts& facts) override;
#ifdef HAVE_DVBRIDGE
  int VideoOutputBitDepth(const VideoPicture* picture) const override;
  //! Hades: the action resendsignal (LinkAgain.h)
  void ResendSignal() override;
  bool NativeDVOutputInUse() const override { return m_outputHandover.HoldsOutput(); }
  //! Hades: Dolby Vision sent as HDR10+ is on for the video (its first payload comes once its first
  //! picture is measured: CHdmiVrrOff wants to know in the commit of the mode)
  bool HDR10PlusExpected() const override { return m_dvPlusOn == 1; }
  //! Hades: HdrAsSdr(), for SetHDR(); never for the picture of the menus in HDR10, whose setting decides that
  //! (CHdr10Menus::State::asSdr, Hdr10MenusSignal())
  bool HdrSentAsSdr(const VideoPicture& picture) const override
  {
    return !m_hdr10MenusSignalling && HdrAsSdr(picture);
  }
  //! Hades: the target that TakeDVLowLatencyMapping() maps Low-Latency to (DVLowLatencyTarget()) is
  //! valid (dvbridge_hdr10_mapping_valid()). Decided once a video (the settings read with it) and a
  //! Dolby Vision block of the display; where it is not, the warning says why, once.
  bool DVLowLatencyTargetUsable() const override;
#endif
  //! Hades: ... and what is left of native Dolby Vision (its end that waits for a change of mode,
  //! a move of it into a mode, a hand-over), a change of mode that a video that opens has told
  //! of, the composition of the interface over HDR, and an output that a flip that did not come
  //! turned off
  bool OutputMoveBlocked() const override;

private:
  //! Hades: videoscreen.hades3dcolour as it was when the video started (Stereo3DChoice())
  std::atomic<int> m_stereo3dChoice{0};
  //! Hades: ... and what Check this setup found of HDR in 3D on the display then (Stereo3DHdr()),
  //! whether the user was told of the check there, and the display's key
  std::atomic<int> m_stereo3dHdr{0};
  mutable std::atomic<bool> m_stereo3dHdrTold{false};
  mutable std::mutex m_stereo3dHdrLock;
  std::string m_stereo3dHdrKey;
  //! reads them for the display that plays (KODI::UTILS::STEREO3D::HDR_IN_3D_FILE)
  void LoadStereo3DHdr();
  //! keeps "told" for the display, where nothing else is kept for it
  void KeepStereo3DHdrTold() const;
  //! Tell the display resources (VideoPlayer, audio engine) that the display is back after a
  //! mode switch, once the configured delay has passed.
  void SendDisplayReset();
  /*!
   * \brief Hades: the flip of the frame before did not come in time (PresentRender()), and is
   *        no longer waited for. What the driver is made to do about it.
   * \return whether the commit of this frame waits
   */
  bool FlipStalled();
  //! Hades: ... it came, as flips do
  void FlipCame();
  //! Hades: the output that FlipStalled() turned off and could not turn on again: asked with the
  //! commit of a frame, after 1 s and then less often (up to once a minute), until the driver
  //! takes it
  void FlipOutputOn();
  //! Hades: ... and one that a change of mode from scratch could not turn on again
  //! (CWinSystemGbm::FlipModeFromScratch())
  void OutputLeftOff() override;
  //! Hades: how many buffers of the window the GBM implementation lets Kodi hold at once
  //! (CGBMSurface::MostHeld()), said once for each window once it is known
  void TellWindowBuffers();
  const void* m_windowBuffersTold{nullptr};
  //! Hades: the lines between the two eyes of a frame drawn for 3D frame packing, which no eye is
  //! drawn on, made black before the frame is swapped (StereoGap.h); said once for each layout
  void ClearStereoGap();
  std::array<int, 6> m_stereoGapTold{};
  //! Hades: interlaced (a passive 3D display): drawn top and bottom, its lines interleaved before the
  //! frame is swapped (CStereoRowInterleave, with OpenGL ES 3); where that fails, the frame goes out
  //! as it was drawn, and kodi.log says why, once
  bool SupportsStereo(RenderStereoMode mode) const override;
  bool DrawsInterlacedAsTopAndBottom() const override;
  void InterleaveStereoRows();
  void ReleaseStereoRows();
  std::unique_ptr<KODI::WINDOWING::GBM::CStereoRowInterleave> m_stereoRows;
  std::string m_stereoRowsTold;
  //! Hades: the GUI composited over the video of a 3D output was told in kodi.log (CompositeGui());
  //! told again after the composite is set up again
  bool m_compositeEyesTold{false};
  //! Hades: low latency presentation (CWinSystemBase::SetLowLatencyPresentation()) as last said
  bool m_lowLatencySaid{false};
  bool m_flipOutputOff{false};
  std::chrono::steady_clock::time_point m_flipOutputTry{};
  std::chrono::steady_clock::duration m_flipOutputWait{};
  //! Stalls of the flip, and when the output is turned off and on again for them
  CFlipStallRecovery m_flipRecovery;
  //! Hades: where the flips do not come back after a change of mode to HDMI FRL, the menus go to
  //! the TMDS mode of the same size (FRL_MODE_CHANGE::Fallback(), FrlModeChange.h); the resolution
  //! chosen by the user stays. \return whether they go (the commit of this frame then waits)
  bool FallBackToTmdsMode(std::chrono::steady_clock::time_point now);
  //! ... whether this failure went to a TMDS mode, and how many times one did since Kodi started
  //! (when the last change of mode went out: CDRMAtomic::LastModesetAt())
  bool m_frlFellBackHere{false};
  unsigned int m_frlFallbacks{0};
  //! Hades: kodi.log and the journal written to disk (fsync, journalctl --sync) when the flips
  //! stall, at most every 5 s, off the thread that draws: what follows a hang of the display engine
  //! reaches the disk although the PC is then switched off (a kodi.log once ended in
  //! zeroes 22 s before the end of the journal)
  void SyncLogsToDisk(const char* why);
  std::chrono::steady_clock::time_point m_logsSyncedAt{};
  //! Hades: after a hot-plug event of the device, a display that is there again on an HDMI link
  //! that nvidia-drm scrambles has the output turned off and on again once, so that NVKMS tells it
  //! the scrambling again (HotplugRelink.h); from PresentRender(), before the commit of the frame
  void LookForRelink();
  //! ... the hot-plug events of the device that the last look was for
  unsigned int m_relinkHotplugs{0};
  //! ... the outputs of the device as the last look found them (connected, and their EDID),
  //! taken first with the first frame; and the driver of the device
  using RelinkOutputs = std::map<uint32_t, std::pair<bool, std::vector<uint8_t>>>;
  RelinkOutputs m_relinkOutputs;
  bool m_relinkOutputsTaken{false};
  //! ... the probe of the outputs after an event (nvidia-drm), made on a thread of its own (a frame
  //! never waits for it: it held one up for about 250 ms with three displays connected), and the
  //! facts of the event that it is for
  HOTPLUG_RELINK::OffFrame<RelinkOutputs> m_relinkProbe;
  HOTPLUG_RELINK::Facts m_relinkProbeFacts;
  int64_t m_relinkProbeLongestMs{0};
  //! ... starts that probe; only: for no event, just to have the outputs as they are now
  void RelinkProbe(const HOTPLUG_RELINK::Facts& facts, bool only);
  bool m_relinkProbeOnly{false};
  //! ... a look after an event ended without a probe (HOTPLUG_RELINK::OutputsRefreshed())
  bool m_relinkNotProbed{false};
  //! ... the look after an event, from the outputs that the probe found (nvidia-drm) or without
  //! them (nullptr): the facts of the output now, the read of the display's SCDC, the decision
  void RelinkWithOutputs(HOTPLUG_RELINK::Facts facts, RelinkOutputs* probed);
  std::string m_relinkDriver;
  //! ... when the output was last turned off and on for it
  bool m_relinkDone{false};
  std::chrono::steady_clock::time_point m_relinkAt{};
  //! ... the facts of the output now: on, its link, its depth, native Dolby Vision (for the look
  //! after an event, and again when the read of the display's SCDC answers)
  void RelinkOutputFacts(HOTPLUG_RELINK::Facts& facts, int& bpc);
  //! ... what the facts call for, done: the log, and the output turned off and on
  void RelinkDecide(HOTPLUG_RELINK::Facts facts, int bpc, const std::string& scdc);
  //! Hades: the output turned off and on, with what plays, because somebody asked for the signal to
  //! be sent again (ResendSignal(), LinkAgain.h); any driver, any connector
  void LookForLinkAgain();
  //! ... the read of the display's SCDC, made on a thread of its own (a frame never waits for
  //! it), the facts that it is for, and when it began
  std::future<HOTPLUG_RELINK::ScdcRead> m_relinkRead;
  //! ... it is the first look of an event, before anything is probed (HOTPLUG_RELINK::FirstLook())
  bool m_relinkReadFirst{false};
  HOTPLUG_RELINK::Facts m_relinkFacts;
  //! ... and the verdict of the event before (HOTPLUG_RELINK::AtInfo()); none before the first
  std::optional<HOTPLUG_RELINK::Verdict> m_relinkVerdict;
  std::chrono::steady_clock::time_point m_relinkReadAt{};
  //! Hades: HDR of more than 8 bits that the parameters of nvidia-modeset made (HdrMoreBits.h):
  //! what went out in the mode of the last depth question (ProbeOutputDepth()), and whether the
  //! display locked onto it, read from its SCDC a moment after (LookForHdrLock(), from
  //! PresentRender(), after LookForRelink()); a mode that it did not lock onto steps down a level
  void HdrMoreBitsWentOut(std::optional<uint64_t> link, unsigned int bpc);
  void LookForHdrLock();
  //! Hades: whether the display locked onto deep colour above 340 MHz (DeepColourLock.h)
  void LookForDeepLock();
  //! Hades: underscanned in the AVI InfoFrame of every picture, as the setting says
  //! (AviUnderscan.h): nvidia-modeset.hades_avi_underscan written LOOK_AFTER_MS after the first
  //! frame of Kodi's start and after each change of the setting (m_aviUnderscanLook), and the output
  //! turned off and on where it has to go out now; the time of that first frame
  void LookForAviUnderscan();
  std::optional<std::chrono::steady_clock::time_point> m_aviUnderscanSince;
  //! Hades: the plan of the speakers of the player information (SpeakerPlan.h): what the stream
  //! uses (streamLit, as Speakers() gives it), what Hades sends, what the display or receiver
  //! declares, the objects that it renders and what a downmix folds
  void SpeakerPlanInfo(std::map<std::string, std::string>& info,
                       const std::string& streamLit,
                       const std::string& streamChannels,
                       const std::string& codec,
                       bool sound) const;
  std::future<HOTPLUG_RELINK::ScdcRead> m_deepLockRead;
  HDR_MORE_BITS::Made m_hdrOnOutput{HDR_MORE_BITS::Made::NOTHING};
  bool m_hdrLockArmed{false};
  std::string m_hdrLockKey;
  HOTPLUG_RELINK::Link m_hdrLockLink{HOTPLUG_RELINK::Link::UNKNOWN};
  std::chrono::steady_clock::time_point m_hdrLockAt{};
  std::future<HOTPLUG_RELINK::ScdcRead> m_hdrLockRead;
  //! Hades: the driver of the device in use ("nvidia-drm", "i915", "amdgpu"), read once
  const std::string& DriverName();

  bool m_guiCompositing{false};
  CFrameBufferObject m_guiFbo;
  //! Hades: the GUI pass is drawing into m_guiFbo (BeginGuiComposite() to EndGuiComposite()), and
  //! what add-ons draw in it (CaptureStateBlock(), ApplyStateBlock())
  bool m_guiFboDrawing{false};
  KODI::WINDOWING::GBM::CAddonDraw m_addonDraw;
  bool m_addonCarriedTold{false};
  int m_guiFboWidth{0};
  int m_guiFboHeight{0};
  //! Whether the GUI FBO has a depth buffer (front-to-back rendering); a change makes it again
  bool m_guiFboAttachDepth{false};
  // True when the GUI FBO is empty (no draws this frame); CompositeGui skips composite when true.
  bool m_guiFboClean{false};
  //! Hades: the elements that the GUI pass of this frame drew into the FBO, counted where it ends
  //! (EndGuiComposite()): GetGUIElementCount() is the count of the whole frame, and at
  //! CompositeGui() it also counts what RenderEx() drew since onto the window's buffer (the bitmap
  //! subtitles of an HDR video, OVERLAY::CRenderer::RenderHDROverlays())
  unsigned int m_guiPassElements{0};
  // Whether the GUI render pass will run this frame; set by BeginGuiComposite.
  bool m_guiWillRender{true};
  //! Hades: the GUI pass of this frame runs, and BeginGuiComposite() did not set it up to be
  //! composited over the video (GuiPassUncomposited())
  bool m_guiPassUncomposited{false};
  //! Hades: the GUI pass of this frame is left out and its GUI is the FBO of the frame before
  //! (CDVGuiReuse; the content of m_guiFboClean is that of the last frame drawn)
  bool m_guiReusing{false};
  //! Hades: EndGuiComposite() cleared the window's buffer for a frame whose GUI pass was left out:
  //! the picture and the GUI over it go into it, a whole frame that PresentRender() swaps
  //! (CDVGuiReuse::Presents())
  bool m_guiBackDrawn{false};
  //! Hades: a frame whose GUI was drawn was composited since the FBO was made (CDVGuiReuse::Facts)
  bool m_guiSeen{false};
  //! Hades: RenderEx() drew the picture in this frame, and in the frame before it
  //! (NoteVideoDrawnInRenderEx(); rotated by CompositeGui())
  bool m_guiVideoNow{false};
  bool m_guiVideoLast{false};
  //! Hades: the content of the GUI FBO changes with every frame whose GUI pass draws (it counts
  //! those), and the tile mask of what the GUI can reach (the bridge's pass 7, read back without
  //! waiting) belongs to one of them (DVTilesUpdate(); the composite under scissor rectangles,
  //! CompositeGui())
  unsigned m_guiGen{1};
  unsigned m_tilesGen{0};
  bool m_tilesPending{false};
  bool m_tilesUse{false};
  //! ... the mask of the packer's pass 7 (TILES_PACKER: native Dolby Vision output in the source
  //! transport), or of the GUI texture itself (dvbridge_guimask.h): for the composite of the Dolby
  //! Vision frames that have no pass 7 (the converted transport) with its rows turned over, as the
  //! composite turns the texture over there (TILES_GUI_DV), or for the HDR10/HLG composite as it is
  //! (TILES_GUI_HDR). Only the composite it was made for may use it.
  static constexpr int TILES_PACKER = 1;
  static constexpr int TILES_GUI_DV = 2;
  static constexpr int TILES_GUI_HDR = 3;
  int m_tilesKind{0};
  //! ... this frame's pass 7 mask was asked for, or came (the GUI texture's is not made then);
  //! false at the start of every frame (BeginGuiComposite())
  bool m_packerTried{false};
  //! ... the mask of the GUI texture that waits is for the Dolby Vision composite
  bool m_hdrMaskDv{false};
  std::vector<dvbridge_tile_rect> m_tilesRects;
  void DVTilesUpdate(bool wanted);
  struct dvbridge_guimask* m_guiMask{nullptr};
  bool m_hdrMaskPending{false};
  std::vector<uint8_t> m_hdrTiles;
  //! Hades: the HDR composite: the mask of the GUI texture, once for each content of it that stays
  //! for a frame (HdrTilesUpdate(): asked for at the first frame whose GUI pass was left out)
  void HdrTilesUpdate(bool dolbyVision);
  std::chrono::steady_clock::time_point m_guiHdrLogAt{};
  CDVGuiReuse m_dvGuiReuse;
  CDVGuiReuse::Facts GuiReuseFacts() const;
  void DVGuiReuseTell();

  std::unique_ptr<CGuiCompositeShaderGLES> m_compositeShader;
  //! Hades: a new value whenever the program or the tables of the GUI composite are made: the key
  //! of the composite for the Dolby Vision bridge's GUI cache (CDVBridgeGLES::SetDrawnOver())
  uint64_t m_compositeRevision{1};
  //! Hades: the composite shader was made with KODI_LIMITED_RANGE for codes of these bits, 0: without
  //! it (the packer of native Dolby Vision output composites the GUI itself only then)
  int m_compositeCodeBits{0};
  //! Hades: the packer composited the GUI itself (said once in the log)
  bool m_dvGuiInPlaceSaid{false};
  //! Hades: ... in Dolby Vision Low-Latency (said once in the log)
  bool m_dvGuiInPlaceLowLatencySaid{false};
  //! Hades: ... in a frame of standard Dolby Vision that goes out converted (said once in the log)
  bool m_dvGuiInPlaceStandardSaid{false};
  //! Hades: ... or why it does not (the composite is not the exact one; said once)
  bool m_dvGuiInPlaceNotExactSaid{false};
  //! Hades: a frame of this native output could not take the GUI over its picture (said once in it)
  bool m_dvGuiTargetSaid{false};
  //! The transfer function the composite LUTs were created for (SetGuiCompositing())
  int m_compositeTransfer{0};
  //! Hades: the composite is into SDR of BT.2020 or DCI-P3 primaries (SetSdrWide(); the transfers
  //! CGuiCompositeShaderGLES::SDR_BT2020 and SDR_P3_D65: CGuiCompositeShaderGLES::IsSdrWide())
  bool m_compositeSdrWide{false};
  //! Hades: what an SDR picture in a wide container is sent with: the settings, the EDID, the connector, the output
  //! (SetSdrWide(), SdrMappedContainer())
  KODI::UTILS::SDRWIDE::Facts SdrWideFacts(bool mapped, int container) const;
  //! A GUI white setting whose LUTs could not be created: not tried again until the setting returns
  //! to the value in use
  int m_compositeWhiteFailed{0};
  //! Hades: ... with this tone curve (videoscreen.hadesguicurve; -1: none failed)
  float m_compositeGammaFailed{-1.0f};
  //! Hades: what the GUI goes out as in HDR (PQ or HLG, its white, its tone curve), told in the log when
  //! it is not what was told last (TellGuiComposite(), from SetGuiCompositing() and BeginGuiComposite())
  void TellGuiComposite();
  //! Hades: the GUI's white that the composite takes (percent of 203 cd/m2): the setting's
  //! (videoscreen.hadesguiwhite), within the peak of the display's target in Dolby Vision Low-Latency
  //! (CDVMenus::LowLatencyWhite())
  int GuiWhiteForOutput() const;
  //! Hades: the bits of the codes that the composite shader is made for with KODI_LIMITED_RANGE:
  //! Kodi compresses the range (UseLimitedColor()), and native Dolby Vision does not hold the
  //! output; else 0
  int CompositeCodeBits();
  int m_compositeToldPQ{-1};
  int m_compositeToldWhite{-1};
  float m_compositeToldGamma{-1.0f};
  //! Hades: publish what the display and the audio output are sent, and the load of the
  //! system, as hades.out.*, hades.audio.*, hades.video.* and hades.sys.* properties of the Home
  //! window for the player information dialog and detail readers. Refresh the values at most
  //! twice a second while the dialog is visible or a reader holds a request. Empty the details
  //! when the dialog and the last reader are both gone. Keep the playback summary until
  //! the video ends or changes (PublishPlaybackSummary()). Reuse the visibility check
  //! from the current output update if it already ran in this frame.
  //! \param opens the dialog is being set up, and has no controls yet (PlayerInfoOpens())
  void PublishPlayerInfo(bool summary = false,
                         std::optional<bool> visible = std::nullopt,
                         bool opens = false);
  //! Hades: the playback summary: decided on with what is published of Dolby Vision (PublishDVInfo(),
  //! at most twice a second, not at every frame), its keys emptied when a video ends or another
  //! begins, published once its facts have settled, and its state and video published after them
  void PublishPlaybackSummary(const std::map<std::string, std::string>& info,
                              std::chrono::steady_clock::time_point now);
  KODI::UTILS::PLAYBACK_SUMMARY::CSummary m_playSummary;
  //! Hades: what CPlaybackWatch looks at, twice a second (info: what was just published)
  void WatchPlayback(const std::map<std::string, std::string>& info,
                     std::chrono::steady_clock::time_point now);
  //! Hades: the line of the player information over the video (CGUIDialogHadesMiniInfo): its words,
  //! and the part of the screen that is picture
  void UpdateMiniInfo(unsigned int video,
                      bool ready,
                      const KODI::UTILS::START_BADGES::Badges& badges,
                      std::chrono::steady_clock::time_point now);
  void MiniInfoArea();
  std::string m_playStatePublished; //!< hades.play.state as published
  std::string m_playIdPublished; //!< hades.play.id as published
  //! What the display is sent (hades.out.hdrtype), "sdr" on a connector that cannot send HDR
  std::string m_outputSent;
  bool m_playerInfoShown{false}; //!< the values are published (the page, or the check)
  bool m_playerInfoPage{false}; //!< the page itself is shown (what changes on it is lit)
  //! Home may be cleared or replaced between the two publishers' calls.
  uint64_t m_outputHomeEpoch{0};
  uint64_t m_detailsHomeEpoch{0};
  //! Whether a reader wants details, checked at most twice a second.
  KODI::UTILS::PLAYERINFO::CPolledFlag m_checkRunning;
  std::chrono::steady_clock::time_point m_playerInfoTime{};
  std::map<std::string, std::string> m_playerInfoPublished;
  std::string m_readerPicture; //!< Last detail record sent to this Home, empty without a reader.
  //! Hades: what the player said of the sound named no speaker since (with the page open), in the
  //! video of that number (DVBRIDGE::VideoNumber()); kodi.log says so once a video, after 3 s
  std::chrono::steady_clock::time_point m_speakersUnknownSince{};
  unsigned int m_speakersUnknownVideo{0};
  //! Hades: what kodi.log said last of the speakers that the display or receiver declares
  //! (SpeakerPlanInfo())
  mutable std::string m_speakersDeclaredSaid;
  bool m_speakersUnknownSaid{false};
  //! Hades: the values of the player information that changed a moment ago (lit for 750 ms of the
  //! two beats a second that publish them), from both publications
  KODI::UTILS::PLAYERINFO::CChangeFlash m_infoFlash;
  std::string m_playerInfoDriver; //!< the name of the DRM driver, asked once
  std::string m_playerInfoDriverVersion; //!< its version (the NVIDIA driver's own), asked once
  //! Hades: what the display declares (hades.tv.*), published for every skin when Kodi starts,
  //! after each hot-plug event and each new output (m_displayDeclaresGen), and when the display
  //! information is another one (DeclaredDisplay(): another display, or another EDID); not at each
  //! publication (PublishDisplayDeclares())
  std::shared_ptr<const KODI::UTILS::CDisplayInfo> m_declaresPublishedDisplay;
  unsigned int m_declaresPublishedGen{0};
  //! Hades: the use and the temperature of the GPU that draws, read by a thread of their own
  //! (GPUSENSORS::CSampler: made when the dialog is first shown; what it opens is let go when the
  //! dialog closes)
  std::unique_ptr<GPUSENSORS::CSampler> m_gpuSensors;
  std::string m_gpuSensorsHow; //!< where the values came from, as last written to the log
  //! Hades: what the output sends now, as its driver says it, SDR too (OutputSaid.h): asked with each publication of
  //! what goes out, read on another thread; nothing in it that is not known. Render thread.
  OUTPUT_SAID::Said OutputSaid(bool again);
  //! ... the reading of the output in use, for another thread; empty for a driver that says nothing
  std::function<OUTPUT_SAID::Said()> OutputReading() const;
  //! ... and its lines in the log: before a video, when it has begun, and one and five seconds in the menus after it
  void LogOutputAround(std::chrono::steady_clock::time_point now);
  std::unique_ptr<OUTPUT_SAID::CReader> m_outputReader;
  std::unique_ptr<OUTPUT_SAID::CMoments> m_outputMoments;
  std::unique_ptr<OUTPUT_SAID::CHold> m_outputDiffers; //!< the difference that the player information tells
  std::string m_outputSaidLine; //!< as last written to the log
  std::string m_outputSaidInMenus; //!< as last read while no video played
  //! Hades: amdgpu's power profile while the Dolby Vision bridge draws, and its clock for the log
  //! (GPUPOWER::CGPUPowerProfile: made with the window system, for the GPU that Kodi draws with)
  std::unique_ptr<GPUPOWER::CGPUPowerProfile> m_gpuPower;
  //! Hades: the memory clock of an NVIDIA card kept above those of rest while a video plays (GpuClockHold.h)
  void HoldGpuClock(bool video);
  std::unique_ptr<AE::GPUHOLD::CAsyncHold> m_gpuClock;
  bool m_gpuClockHeld{false};
  std::string m_gpuClockCard; //!< its PCI address; empty: Kodi does not draw with one
  unsigned int m_gpuPowerSerial{0}; //!< the last converted picture told to it as drawn
#ifdef HAVE_DVBRIDGE
  //! Hades: how the pictures of the video keep up, second by second (VideoPictureChosen())
  GPUPOWER::CPaceWindow m_paceWindow;
  //! A window of the fidelity step-down, for the clock of the GPU
  void GpuPowerPace(const CDVStepDown::Step& step);
  //! ... and of the levels under the GUI (CDVGuiStep, CDVGuiLevel)
  template<typename Step>
  void GpuPowerGuiPace(GPUPOWER::PaceReport::From from, const Step& step)
  {
    if (step.frames)
      ClockFirst(from, step.held, step.behind,
                 step.presented ? static_cast<double>(step.lost) / step.presented : 0.0, step.averageMs);
  }
  std::unique_ptr<CDVBridgeGLES> m_dvBridge;
  //! Hades: HDR10 measured as Dolby Vision (DVMeasurePicture(), DVMeasuredMetadata()): the
  //! measurement on the GPU and the decisions made of it, the epoch that tells the measurements of
  //! the stream as it plays now from those made before a jump, the pictures queued for measurement
  //! since, and for the log
  struct DVMeasureFree
  {
    void operator()(dvbridge_measure* m) const;
  };
  struct DVMeasuredFree
  {
    void operator()(dvbridge_measured* m) const;
  };
  std::unique_ptr<dvbridge_measure, DVMeasureFree> m_dvMeasure;
  std::unique_ptr<dvbridge_measured, DVMeasuredFree> m_dvMeasured;
  bool m_dvMeasureFailed = false;
  std::atomic<bool> m_dvMeasureRestart{false};
  uint64_t m_dvMeasureEpoch = 0;
  std::deque<double> m_dvMeasureSubmitted;
  double m_dvMeasuredPts = DVD_NOPTS_VALUE;
  unsigned int m_dvMeasureFrames = 0, m_dvMeasureLate = 0, m_dvMeasureCuts = 0;
  bool DVMeasureReady();
  void DVMeasuredMetadata(const CDVBridgeGLES::Layer& layer, CDVMetadataBuffer& metadata);
  //! Hades: level 5 offsets of a Dolby Vision video that say bars where its picture has content
  //! (dvbridge_l5check.h): a few of its pictures measured, with a measurement of their own (not that of
  //! HDR10 measured as Dolby Vision), and what it finished collected without waiting (m_dvL5InFlight:
  //! nothing is asked of the GPU while none is in flight)
  std::unique_ptr<dvbridge_measure, DVMeasureFree> m_dvL5Measure;
  bool m_dvL5MeasureFailed = false;
  unsigned int m_dvL5InFlight = 0;
  dvbridge_l5check m_dvL5Check{};
  void DVCheckL5(const CDVBridgeGLES::Layer& layer, const CDVMetadataBuffer& metadata, bool skip);
  void DVL5Measured(const dvbridge_measured_raw* raw, uint64_t tag);
  //! Hades: HDR10+ sent as Dolby Vision where the stream's statistics are missing
  //! (CDVHdr10PlusFill): the decisions, the last picture presented (a jump of the video starts the
  //! scenes again) and what went out with it (the same again where it is drawn again), and for the
  //! log; m_dvFillRestart: a video ended (render thread takes it)
  CDVHdr10PlusFill m_dvFill;
  std::atomic<bool> m_dvFillRestart{false};
  double m_dvFillPts = DVD_NOPTS_VALUE;
  CDVHdr10PlusFill::Out m_dvFillLast;
  bool m_dvFillHaveLast = false;
  unsigned int m_dvFillFrames = 0;
  bool m_dvFillTold = false;
  void DVHdr10PlusMetadata(const CDVBridgeGLES::Layer& layer,
                           CDVMetadataBuffer& metadata,
                           unsigned int kind);
  void DVHdr10PlusFillTell(const char* when);
  //! Hades: the bridge that reconstructs for output as HDR10. Apart from the one of native
  //! output, whose state it does not touch.
  std::unique_ptr<CDVBridgeGLES> m_dvConvertBridge;
  //! Hades: m_dvConvertBridge, made where there is none (for pictures of Dolby Vision that are
  //! reconstructed: with the composer and the gamut table of the settings) and initialized; nullptr
  //! where it cannot be (render thread)
  CDVBridgeGLES* ConversionBridge(bool dolbyVision);
  std::atomic<bool> m_dvConvertDisabled{false};
  std::atomic<bool> m_dvConvertWithheld{false}; //!< see DisableDVConversion()
  std::string m_dvConvertWhy; //!< see DVConversionWhy()
  std::atomic<bool> m_dvConvertHdr10Refused{false}; //!< see RefuseDVConversionHdr10()
  std::atomic<bool> m_dvConvertDisplay{false}; //!< see SupportsDVConversion()
  std::atomic<bool> m_dvConvertSdr{false}; //!< see SupportsDVConversionToSdr()
  //! when a picture was last drawn that way (render thread), for the player information
  std::chrono::steady_clock::time_point m_dvConvertShown{};
  //! Hades: the fidelity step-down of the pictures reconstructed that way, where the GPU cannot keep up (the rule of
  //! native output, CDVConvertStep); render thread. Its picture formats (CDVFrameLoad), the settings as read for the
  //! video, the new picture of this pass (committed with it), the seeks seen, and its GPU timers, each with the
  //! picture it times
  CDVConvertStep m_convStep;
  CDVFrameLoad m_convLoad;
  bool m_convStepRead = false;
  bool m_convStepTold = false;
  CDVConvertStep::Frame m_convStepDrawn;
  //! ... and whether the picture of this pass was drawn now (any view of a 3D one), not shown again from what was
  //! drawn before (CDVBridgeGLES::ConversionDrawnNow()): only such a picture is a new one
  bool m_convDrawnNow = false;
  //! Hades: the pictures of Dolby Vision rebuilt are drawn with the upscaler (RenderDVConversion()):
  //! the step-down neither times them nor lowers their level, and begins again once it is off
  bool m_convUpscaled = false;
  // Hades: the flips of the commits that carry a picture of Kodi's renderer, on a GPU without a timer (CFlipChain):
  // the picture of this pass (KodiPictureDrawn()), and what came back, until the renderer takes it (at most
  // KODI_FLIPS_KEPT)
  KODI::CHROMA::CFlipChain m_kodiFlips;
  int m_kodiFlipDrawn = -1;
  std::vector<KODI::CHROMA::CFlipChain::Outcome> m_kodiFlipOutcomes;
  static constexpr size_t KODI_FLIPS_KEPT = 256;
  void KodiFlipTold(int64_t flipNs, bool carries);
  int m_gpuTimestampBits = -1; //!< GpuTimestampBits(); -1: not asked yet
  // Hades: the frames that Kodi lost in steady playback, for the sentence of the overview
  // (KODI::UTILS::PLAYERINFO::CLostFrames), watched for as long as a video plays (WatchPlayback()): the
  // video they are of, the outputs of videos set up (SetVideoOutput()) and the emptyings of the
  // renderer's queue (seeks, chapters, changes of stream: m_dvStepSeeks) that it last restarted with
  KODI::UTILS::PLAYERINFO::CLostFrames m_lostFrames;
  std::atomic<unsigned int> m_videoOutputs{0};
  unsigned int m_lostFramesVideo = 0;
  unsigned int m_lostFramesOutputs = 0;
  unsigned int m_lostFramesSeeks = 0;
  unsigned int m_convSeeksSeen = 0;
  struct ConvTimer
  {
    GLuint begin = 0, end = 0;
    bool begun = false, pending = false;
    bool invalid = false;
    CDVConvertStep::Frame frame;
  };
  std::array<ConvTimer, 4> m_convTimers{};
  unsigned int m_convTimerIndex = 0;
  bool m_convTimersMade = false;
  //! ... the level of a new picture of this format (the settings read once a video, and what changed told)
  int ConvStepLevel(uint64_t format, unsigned int ladder);
  //! ... its GPU time: begun before the bridge draws it, ended after (frame: the picture it was; none: nothing
  //! reconstructed, not measured), and the times that are back given to CDVConvertStep
  void ConvTimerMark(bool begin, const CDVConvertStep::Frame& frame = {});
  void ConvTimerCollect();
  void ConvTimersFree();
  //! ... what changed, in kodi.log
  void ConvStepReport(const CDVStepDown::Step& step, uint64_t format);
  //! the mapping to the display of the renderer configured last (TakeDVConversionMapping()),
  //! and whether one was taken yet; render thread
  dvbridge_hdr10_mapping m_dvConvertMapping{};
  bool m_dvConvertMappingSet = false;
  //! Hades: a mapping as the settings saved give it, where the picture profile of the video changed it (profiled),
  //! for the video analyser's comparison (ScopesAside()); render thread
  struct WithoutProfile
  {
    bool profiled = false;
    dvbridge_hdr10_mapping mapping{};
  };
  //! ... of m_dvConvertMapping (TakeDVConversionMapping(), TakeHdr10AdaptMapping())
  WithoutProfile m_dvConvertWithout;
  //! Hades: a mapping made again as it was taken: as the picture profile of the video gives its settings now
  //! (profiled: set where it gave any), or with the settings saved (saved). Kept with the mapping in use, for a
  //! profile chosen while the video plays (ProfileMappingsReread()); render thread
  using MakeMapping = std::function<dvbridge_hdr10_mapping(bool saved, bool* profiled)>;
  MakeMapping m_dvConvertMake;
  bool m_dvConvertMappingPlain = false; //!< ... for a picture that is not reconstructed
  std::atomic<bool> m_plainDisabled{false}; //!< see SupportsPlainMapping()
  //! Hades: videoscreen.hadeshdrassdr as it was when the video started (DVBRIDGE::HdrAsSdr; NEVER
  //! where the output sends no HDR anyway), and whether a picture of the video was sent as SDR by
  //! it (said in the log then, once): HdrAsSdr()
  std::atomic<int> m_hdrAsSdr{0};
  mutable std::atomic<bool> m_hdrAsSdrTold{false};
  //! Hades: a 3D video (KODI::UTILS::STEREO3D): drawn by the bridge a view at a time (RenderStereoParts(): the
  //! textures of each view, the part being drawn, and the step-down level of the first view of the frame), what
  //! the choice for 3D video did (said once a video), and what the video goes out as (NoteStereoVideo()); serial: of
  //! the picture (CDVBridgeGLES::PrepareConversion()), whose views are copied out once while it is shown
  int RenderStereoParts(
      const CDVBridgeGLES::Layer& layer,
      const CRect& source,
      const CRect& dest,
      unsigned int serial,
      const std::function<int(const CDVBridgeGLES::Layer&, const CRect&, const CRect&)>& draw);
  bool PartCopyAvailable() const;
  void StereoPartsLetGo();
  //! Hades: a picture of a 2D video in a window split between the eyes (the GUI side by side or top
  //! and bottom, as for AR glasses): its source and destination cut to the eye that Kodi draws now,
  //! in that eye's coordinates, and the shift of its copy to where that eye lies in the window
  //! (KODI::UTILS::STEREO3D::PlainEyePlace()); nothing changed where the window is not split.
  //! \return false where nothing of the picture is within the eye
  bool PlainPictureEye(CRect& source, CRect& dest, int& shiftX, int& shiftY);
  dvbridge_gl_part m_stereoParts[2]{};
  bool m_stereoPartsHeld{false};
  bool m_stereoPartFailTold{false};
  KODI::UTILS::STEREO3D::Role m_stereoRole{KODI::UTILS::STEREO3D::Role::NONE};
  int m_stereoLevel{0};
  mutable std::atomic<bool> m_stereo3dChoiceTold{false};
  std::atomic<const char*> m_stereo3dSignal{""};
  std::atomic<const char*> m_stereo3dBy{""};
  //! Hades: the output would send the HDR of a video, as it was when the video started:
  //! HdrAsSdrChoosable()
  std::atomic<bool> m_hdrOutputOn{false};
  //! Hades: HDR10 adapted to the display (Hdr10AdaptWanted()): decided in this video (a new video,
  //! any thread), what was decided and with what setting (render thread), when a picture was last
  //! drawn so (for the player information), and what it costs (the line of every 10 s: the pictures
  //! mapped, kept and not mapped, and the GPU time of each, GL timestamps read back on a later frame
  //! as for native output, never waited for)
  //! (Hades: the decision, decided once a video and read from any thread: HDR10_ADAPT::CState; when
  //! a picture was last drawn so, steady ns, read by the player information; and the video the line
  //! of every 10 s is of, render thread)
  HDR10_ADAPT::CState m_hdr10Adapt;
  std::atomic<int64_t> m_hdr10AdaptShownNs{0};
  uint32_t m_hdr10AdaptStatsVideo = UINT32_MAX;
  //! The decision of a picture, made in local (HDR10_ADAPT::Decide()), and what it is told with
  HDR10_ADAPT::CState::Snapshot Hdr10AdaptDecide(const VideoPicture& picture, bool& peakSet);
  void Hdr10AdaptTell(const HDR10_ADAPT::CState::Snapshot& s, bool peakSet, bool hdr10Plus) const;
  struct Hdr10AdaptStats
  {
    std::chrono::steady_clock::time_point start{};
    unsigned int mapped = 0, kept = 0, notMapped = 0, timed = 0;
    double gpuSumMs = 0, gpuMaxMs = 0;
    KODI::UPSCALER::SlowRun slow; //!< (the upscaler's: too slow before its 10 s are over)
    void Add(double ms, double periodMs)
    {
      slow.Add(ms, periodMs);
      ++timed;
      gpuSumMs += ms;
      gpuMaxMs = std::max(gpuMaxMs, ms);
    }
  };
  Hdr10AdaptStats m_hdr10AdaptStats{};
  struct Hdr10AdaptTimer
  {
    GLuint begin = 0, end = 0;
    bool begun = false, pending = false;
    // A query can belong to both reports. Its result may arrive after a settings change.
    bool adapted = false, upscaled = false;
    // Hades: ... and to what the picture has besides (m_bridgeExtras): the generation measured, 0: none
    unsigned int extras = 0;
  };
  std::array<Hdr10AdaptTimer, 4> m_hdr10AdaptTimers{};
  unsigned int m_hdr10AdaptTimerIndex = 0;
  unsigned int m_hdr10AdaptTimerRead = 0;
  bool m_hdr10AdaptTimersMade = false;
  void Hdr10AdaptTimerMark(bool begin,
                           bool adapted = false,
                           bool upscaled = true,
                           bool extras = false);
  // Hades: what the pictures of the conversion bridge have besides (PictureSharpness()), and what is taken back of it
  // where the graphics do not keep up: before the upscaler, and before the fidelity of Dolby Vision rebuilt
  float m_bridgeSharpness = 0.0f;
  bool m_bridgeChromaEdges = false;
  KODI::PICTURE_EXTRAS::Told m_pictureTold;
  KODI::PICTURE_EXTRAS::CMeter m_bridgeExtras;
  unsigned int m_bridgeExtrasSerial = 0; //!< the last picture timed with them
  //! Sets the sharpness of the bridge's copies for the picture in hand (before SetConversionTarget()). \param lowered the
  //! fidelity of the picture was lowered to keep up: it is not sharpened. \return the picture has something besides
  //! \param colour the colour that the user gave the film counts among them (3.0): not for Dolby Vision rebuilt, whose
  //! fidelity steps down with it, as for any other picture of it (CDVConvertStep)
  bool BridgeExtras(bool bands, bool lowered, KODI::PICTURE_EXTRAS::Primaries primaries, bool colour = false);
  //! ... whether this picture is a new one, to be timed with them
  bool BridgeExtrasNew(unsigned int serial);
  void BridgeExtraTaken(KODI::PICTURE_EXTRAS::Extra extra, const std::string& why);
  std::chrono::steady_clock::time_point m_sdrLinkAsked{};
  bool m_sdrLink8 = false;
  void Hdr10AdaptTimerCollect();
  void Hdr10AdaptStatsLog(bool end,
                          std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
  // Hades: the upscalers (TakeUpscaler()): the method of the video that plays (OFF: none), whether it
  // failed or was too slow in it, the last line said of it (once a video), and the cost of the
  // pictures drawn with it as they are (RenderUpscaled(): the timers of HDR10 adapted to the display,
  // the line every 10 s, and the check that it keeps up with the display)
  std::atomic<int> m_upscaleMethod{0};
  std::atomic<bool> m_upscaleDisabled{false};
  bool m_upscaleConfirmOverload = false; //!< renderer only, one frame dominated the previous window
  KODI::UPSCALER::PaceRun m_upscalePace; //!< what a higher clock is judged by (UpscaleTimed())
  KODI::CLOCK_FIRST::CHold m_upscaleHold; //!< the upscaler waits for it (UpscaleStatsLog())
  //! A picture drawn with the upscaler took that of the GPU
  void UpscaleTimed(double ms, double periodMs);
  std::string m_upscaleTold;
  // Player information. Never infer what ran from the preferences button.
  bool m_conversionCopied{false};
  bool m_curveFromPlayer{false};
  bool m_upscaleRequested{false};
  bool m_upscaleSmall{false};
  void VideoProcessing(std::map<std::string, std::string>& info,
                       KODI::UTILS::PLAYERINFO::PictureProcessing& processing) const;
  //! Hades (V11): the upscaler of the video is for native Dolby Vision (TakeUpscaler()), on the native bridge
  std::atomic<bool> m_upscaleNative{false};
  // Hades: the 3D LUT of the display (LutFor()): each kind's LUT read and converted off the render thread (CLutLoader:
  // one table of each kind, one file read at a time; made with the first LUT asked for), and the file and range of each
  // kind last asked for (the bridges let go of a table before it goes); the decision for the picture drawn last (none
  // since the output of this video was set up, SetVideoOutput(), until its renderer draws a picture: a bridge, Kodi's
  // own renderer, or the DRM PRIME decoder's, which says that it does not apply it); what was said of it in kodi.log,
  // and the notices shown (once for each file and reason)
  std::unique_ptr<DISPLAY_LUT::CLutLoader<dvbridge_lut>> m_lutLoader;
  struct LutAsked
  {
    std::string path;
    int range = -1;
  };
  LutAsked m_lutAsked[4]; //!< the 3D LUTs for SDR and for HDR, and the greys for each
  //! a file read and converted (the loader's thread): the table, or null and why; the bytes of the file go before it
  //! returns
  static std::shared_ptr<dvbridge_lut> ReadLutFile(const std::string& path, int range, std::string& why);
  struct LutDecision
  {
    bool made = false; //!< a renderer decided, for a picture of this video
    std::string path;
    std::string key; //!< the display (DisplayLutKey())
    DISPLAY_LUT::Output output = DISPLAY_LUT::Output::NONE;
    DISPLAY_LUT::Reason why = DISPLAY_LUT::Reason::NONE;
    std::string detail; //!< (OTHER_KIND, UNREADABLE: why, in English)
    std::chrono::steady_clock::time_point when;
  };
  mutable std::mutex m_lutLock; //!< m_lutNow: decided on the render thread, read by the player information
  LutDecision m_lutNow;
  // Hades (3.0): the rest of the picture by hand (PictureByHandKodi.h) for the picture drawn last (with m_lutLock): what
  // is asked for of it and what became of it
  struct HandDecision
  {
    bool made = false;
    DISPLAY_LUT::Output output = DISPLAY_LUT::Output::NONE;
    bool fine = false; //!< the fine adjustment of the display is out of its centre
    bool fineBad = false;
    bool colour = false; //!< ... and the film's own colour
    std::string greys;
    DISPLAY_LUT::Reason greysWhy = DISPLAY_LUT::Reason::OFF;
    std::string greysDetail;
    BY_HAND::Facts facts; //!< what the state of each part comes from (all but the 3D LUT's and what is below)
    std::array<std::string, BY_HAND::PARTS> why; //!< NOT_USABLE: why, in English
    bool applied = false; //!< the last picture had the steps that LutFor() gave
    bool failed = false; //!< ... or this GPU could not draw them
  };
  HandDecision m_handNow;
  //! (the render thread's, and with no video any) the facts of what is decided, and why a part cannot be used
  BY_HAND::Facts HandFacts(const LutDecision& file, const HandDecision& hand, bool mapped, unsigned int video) const;
  std::string HandWhy(BY_HAND::Part part, const HandDecision& hand, unsigned int video) const;
  // (the render thread's) the steps that LutFor() gave last, those of them that are worked out, and what they are of
  dvbridge_lut_chain m_handChain{};
  BY_HAND::CSteps m_handSteps;
  unsigned int m_handSeen = 0;
  unsigned int m_handVideo = 0;
  dvbridge_hdr10_mapping m_handMapping{};
  std::atomic<unsigned int> m_handChanges{1}; //!< PictureByHandChanged()
  std::atomic<bool> m_handColourOut{false}; //!< HandColourTooSlow(), until the renderer is configured again
  unsigned int m_handHdr10 = 0; //!< the video whose light is that of HDR10's static metadata (FilmPeakInto())
  float m_sceneOwnLight = -1.0f; //!< the brightest of the picture presented now, PQ (SceneOf(), LightOfCurve())
  unsigned int m_handMeasured = 0; //!< ... and the one whose scenes are measured (SceneOf())
  std::atomic<int64_t> m_lutHalfUntil{0}; //!< ShowLutHalf(): the steady clock's
  // Hades (3.0): Measure()
  mutable std::mutex m_measureLock;
  std::shared_ptr<const MEASURE::Picture> m_measure;
  Measured m_measureTold;
  std::atomic<bool> m_measuring{false}; //!< there is one
  std::atomic<bool> m_measuringHdr{false}; //!< ... of HDR10
  //! (the render thread's) the one that LutFor() gave last, kept until another is given; what draws it; and whether it
  //! is in the frame that is to be presented
  std::shared_ptr<const MEASURE::Picture> m_measureGiven;
  std::shared_ptr<dvbridge_lut> m_measureWindow;
  dvbridge_lut_chain m_measureChain{};
  unsigned int m_measureDrawn = 0;
  //! What LutFor() gives while a display is measured; std::nullopt: none is
  std::optional<const dvbridge_lut_chain*> MeasureFor(DISPLAY_LUT::Output output);
  void MeasurePresented();
  std::string m_lutTold;
  std::set<std::string> m_lutNoticed;
  //! the user was asked to turn the DRM PRIME decoder off for the LUT, in this run of Kodi (LutAskPrime())
  std::atomic<bool> m_lutPrimeAsked{false};
  //! what kodi.log says of a LUT read
  static void LutReadSay(const std::string& path, int range, const dvbridge_lut& lut, double ms);
  //! what kodi.log and the screen are told of the decision of now, where it changed
  void LutSay(const LutDecision& d);
  //! the question whether to turn the DRM PRIME decoder off, whose videos no pass of Kodi's video shaders draws (the
  //! application thread, posted by LutSay(); "No" leaves it on)
  void LutAskPrime();
  //! the line of the player information (hades.video.lut): what the renderer of the video decided (nothing before it
  //! drew its first picture)
  std::string LutLine();
  //! Hades (3.0): ... and the rest of what corrects the display by hand (hades.video.byhand): what is in use, or why none
  //! of what is set is; nothing where nothing is set
  std::string HandLine() const;
  //! what the conversion bridge draws now goes out as (m_dvConvertMapping), and the gamut of an SDR output of it
  DISPLAY_LUT::Output ConversionLutOutput() const;
  DISPLAY_LUT::Gamut ConversionSdrGamut() const;
  //! Hades: ... the primaries that those pictures are drawn in, for the weights of their luma (m_bridgeExtras)
  KODI::PICTURE_EXTRAS::Primaries ConversionPrimaries() const;
  //! the words of a reason, in the language of the interface
  static std::string LutWords(DISPLAY_LUT::Reason why);
  Hdr10AdaptStats m_upscaleStats{};
  //! the upscaler of the video on the bridge that draws it (false: it could not be loaded, and it is
  //! turned off for the video)
  bool BridgeUpscaler();
  void UpscaleStatsLog(bool end,
                       std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
  //! Hades: the GPU time by pass of the pictures that the conversion bridge drew (Dolby Vision
  //! converted, HDR10 adapted to the display, the upscaler), the frames sampled by the bridge: a line
  //! of the log every 10 s of them (or what is left at the end), and the passes that took the most for
  //! the System page of the player information (m_convPasses, hades.dv.passes). On the render thread.
  void ConversionPassTimes(bool end,
                           std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
  //! Hades: ... and whether the times in flight are to be trusted (GL_GPU_DISJOINT_EXT, which
  //! libplacebo leaves to Kodi), where no timer of Kodi reads it for that picture
  void ConversionTimesDisjoint();
  std::chrono::steady_clock::time_point m_convPassesStart{}; //!< Hades: the window began
  std::chrono::steady_clock::time_point m_convPassesAt{}; //!< Hades: m_convPasses was made
  std::string m_convPasses; //!< Hades: CDVPassTimes::Compact() of the last window
  // Hades: HDR10 mapped by its own scene (SceneMeasurePicture(), SceneOf()): the setting as it was
  // when the video started, a measurement of its own (as that of HDR10 measured as Dolby Vision, the
  // average without dovi_tool's floor), what decides from it, the epoch of the stream as it plays,
  // the pictures queued since, and for the log
  std::atomic<bool> m_sceneWanted{false};
  std::atomic<bool> m_sceneRestart{false};
  std::atomic<int> m_sceneBrightness{0}; //!< Hades: DVBRIDGE_HDR10_BRIGHTNESS_*
  std::atomic<int> m_sceneHighlights{0}; //!< Hades: 0 off, 1 low, 2 medium, 3 high
  bool m_sceneMeasuredBurnt = true; //!< what m_sceneMeasured was made with: FilmByHand::leaveBurnt
  bool m_sceneBurntTold = false;
  std::atomic<bool> m_sceneSpecks{false};
  float m_sceneMeasuredLeaveOut = 0.0f; //!< Hades: the share m_sceneMeasured was made to leave out
  std::unique_ptr<dvbridge_measure, DVMeasureFree> m_sceneMeasure;
  std::unique_ptr<dvbridge_measured, DVMeasuredFree> m_sceneMeasured;
  bool m_sceneMeasureFailed = false;
  uint64_t m_sceneEpoch = 0;
  std::deque<double> m_sceneSubmitted;
  double m_scenePts = DVD_NOPTS_VALUE;
  // Hades (3.0): what the user set by hand of the film's peak and of the times of its scenes (render thread), read again
  // where any of the picture by hand changed (m_handChanges) or the video is another one
  struct FilmByHand
  {
    unsigned int changes = 0;
    unsigned int video = 0;
    KODI::WINDOWING::GBM::BY_HAND::Speeds speeds;
    float peak = 0.0f;
    bool raisedBlack = false;
    bool leaveBurnt = true;
  };
  const FilmByHand& FilmNow(unsigned int video);
  FilmByHand m_film;
  /*!
   * \brief Hades (3.0): a picture of a film that Hades maps, before it is drawn, for the black of that film, which is
   *        learned over the whole of it whether it is asked for or not (dvbridge_film_black.h): its darkest in PQ (under 0: not
   *        known) and whether it starts a scene
   */
  void FilmBlackSeen(unsigned int video, double pts, float dark, bool cut);
  //! ... and the mapping of now with it, where the user asked for it (videoscreen.hadesraisedblack)
  dvbridge_hdr10_mapping WithFilmBlack(const dvbridge_hdr10_mapping& mapping, unsigned int video);
  dvbridge_film_black m_filmBlack{};
  unsigned int m_filmBlackVideo = 0;
  double m_filmBlackPts = DVD_NOPTS_VALUE;
  float m_filmBlackTold = 0.0f;
  std::atomic<KODI::WINDOWING::GBM::BY_HAND::FilmBlack> m_filmBlackNow{};
  //! Hades (3.0): what a mapping has of the picture by hand, to kodi.log
  static void HandTell(const char* what, const dvbridge_hdr10_mapping& mapping);
  dvbridge_scene_map m_sceneMap{};
  unsigned int m_sceneFrames = 0, m_sceneLate = 0;
  bool m_sceneTold = false;
  bool SceneMeasureReady();
  //! Hades: Dolby Vision sent as HDR10+ (DVConversionHDR10Plus()): what decides and what samples,
  //! the picture being taken into the decisions, whether it is on in this video (-1: not decided
  //! yet), the time of the last picture measured, frames for the log (render thread); a new video
  //! (any thread), and whether frames go out with it now (for the player information)
  struct DVPlusFree
  {
    void operator()(dvbridge_dvplus* m) const;
    void operator()(dvbridge_dvplus_gl* g) const;
    void operator()(dvbridge_dvplus_picture* p) const;
  };
  std::unique_ptr<dvbridge_dvplus, DVPlusFree> m_dvPlus;
  std::unique_ptr<dvbridge_dvplus_gl, DVPlusFree> m_dvPlusGl;
  std::unique_ptr<dvbridge_dvplus_picture, DVPlusFree> m_dvPlusPicture;
  int m_dvPlusOn = -1;
  double m_dvPlusMeasuredPts = DVD_NOPTS_VALUE;
  unsigned int m_dvPlusFrames = 0;
  //! Hades: the first picture of a scene, presented now (DVConversionHDR10Plus()), waits for its own
  //! measurement where that fits before the next vblank (DVPlusMeasure()); how many did, could not
  //! by then, or had no time to wait (no vblank to tell it)
  double m_dvPlusStartPts = DVD_NOPTS_VALUE;
  //! Hades: the target of Low-Latency was set by hand (TakeDVLowLatencyMapping())
  bool m_dvLowLatencyManual = false;
  //! Hades: the target of Low-Latency, of the display's Dolby Vision block dv or set by hand (manual,
  //! videoscreen.hadesdvllmanual), without what the picture adds to the mapping (the gamut of its
  //! mastering display): the part of TakeDVLowLatencyMapping() that DVLowLatencyTargetUsable() judges
  //! Hades: the mapping of TakeDVConversionMapping() as the picture profile of the video gives its settings
  //! (profiled: set where it gave any), or with the settings saved (saved)
  dvbridge_hdr10_mapping DVConversionMappingOf(const VideoPicture& picture,
                                               bool sdr,
                                               bool plain,
                                               bool libplaceboKnee,
                                               int sdrContainer,
                                               bool saved,
                                               bool* profiled) const;
  /*!
   * \brief Hades: the pictures that the video analyser measures aside, while it is open (HADES_SCOPES::TapAside()),
   *        drawn by bridge (CDVBridgeGLES::DrawAside()) outside the time of the frame's own work: of a picture
   *        of Dolby Vision that Hades maps (metadata given), the picture as composed, its input; of a picture
   *        whose mapping (mapping) the picture profile of the video changed (without), the picture as the
   *        settings saved map it. Nothing of the frame's picture changes.
   * \param view the part of the picture shown and its size on the output (its place there is not read)
   * \param afterInput HADES_SCOPES::TapInput() was asked for this picture before, in this frame
   * \return true where anything was drawn aside (work of the GPU that is not the frame's own)
   */
  bool ScopesAside(CDVBridgeGLES& bridge,
                   const CDVBridgeGLES::Layer& layer,
                   const AVFrame* enhancement,
                   const CDVMetadataBuffer* metadata,
                   const dvbridge_plain* plain,
                   const dvbridge_view& view,
                   const dvbridge_hdr10_mapping& mapping,
                   const WithoutProfile& without,
                   bool lowLatency,
                   bool afterInput);
  //! (saved: with the settings saved, not those that the picture profile gives; profiled: set where the
  //! profile gave any)
  dvbridge_hdr10_mapping DVLowLatencyTarget(const UTILS::DolbyVideoBlock& dv,
                                            bool& manual,
                                            bool saved = false,
                                            bool* profiled = nullptr) const;
  //! Hades: DVLowLatencyTargetUsable(), and what it was decided for (the video, and the values of
  //! the block); any thread
  mutable std::mutex m_dvLlTargetLock;
  mutable bool m_dvLlTargetKnown = false;
  mutable bool m_dvLlTargetUsable = true;
  mutable std::array<double, 10> m_dvLlTargetKey{};
  unsigned int m_dvPlusStartsWaited = 0, m_dvPlusStartsLate = 0, m_dvPlusStartsNoTime = 0;
  //! Hades: first pictures of a scene that came while the output changed mode (DVPlusMeasure())
  unsigned int m_dvPlusStartsModeChange = 0;
  bool m_dvPlusNoVBlankTold = false;
  //! ... of those that did, how many by the vblank and how many by the last flip (m_dvPlusClock)
  unsigned int m_dvPlusStartsByVBlank = 0, m_dvPlusStartsByFlip = 0;
  //! Hades: ... those timed but too close to the next refresh to wait (they went out as the ones with
  //! nothing to time them by do: with the metadata of the scene before); 1.0 RC4 counted them with those
  unsigned int m_dvPlusStartsTooClose = 0;
  //! Hades: what the vblank ioctls answered last (CDVPlusVBlank), for the log
  mutable int m_dvPlusVBlankSeqError = 0, m_dvPlusVBlankLegacyError = 0;
  //! where the vblanks are: the vblank ioctl, else the last flip (PresentRender() gives it the
  //! flips, while Dolby Vision goes out as HDR10+)
  CDVPlusClock m_dvPlusClock;
  //! Hades (3.0.1): when the output refreshed last, told after each pass (RefreshGrid.h)
  void NoteRefresh();
  bool m_refreshNoVBlank{false}; //!< the driver has no vblanks
  bool m_dvStartRefreshAsked{false}; //!< a commit was made for it since m_dvStartWaits
  //! the period of the mode now, ns (0: not known)
  int64_t DVPlusPeriodNs() const;
  //! Hades: the values that go out, for the log
  std::string DVPlusValues(const dvbridge_dvplus_stats& stats) const;
  void DVPlusCollect();
  //! the time of the last vblank of the output (CLOCK_MONOTONIC, ns), 0 where it cannot be had
  int64_t DVPlusLastVBlankNs() const;
  std::atomic<bool> m_dvPlusRestart{false};
  //! Hades: ... because the user chose another output in the middle of the video
  //! (DVConversionChoiceChanged()): HDR10+ that starts or ends then (DVPlusMidVideo())
  std::atomic<bool> m_dvPlusChoiceRestart{false};
  void DVPlusMidVideo(bool wasSending, bool sends);
  std::atomic<bool> m_dvPlusSending{false};
  void DVPlusMeasure(const CDVBridgeGLES::Layer& layer, const CDVMetadataBuffer& metadata);
  void DVPlusEnd();
  //! Hades: the first picture of a video in the commit of its mode, where the driver needs HDR10+
  //! there (CDVPlusModeStart): waits for its measurement, else provisional metadata. True when
  //! this picture was that one.
  bool DVPlusModeStart(const CDVBridgeGLES::Layer& layer, const CDVMetadataBuffer& metadata);
  bool m_dvPlusModeStartDone = false; //!< ... looked at in this video already
  //! ... the provisional metadata sent with it, kept until the first measurement
  //! (CDVPlusModeStart::KeepProvisional()), and the pictures sent with them since
  std::optional<std::array<uint8_t, 27>> m_dvPlusProvisional;
  //! Packet of the last reconstruction, before the overlay bit. A fallback can copy that picture again.
  std::optional<std::array<uint8_t, 27>> m_dvPlusCopied;
  unsigned int m_dvPlusProvisionalFrames = 0;
  //! Hades: the mapping of Dolby Vision Low-Latency (TakeDVLowLatencyMapping()), and whether one was
  //! taken yet; render thread
  dvbridge_hdr10_mapping m_dvLowLatencyMapping{};
  bool m_dvLowLatencyMappingSet = false;
  //! Hades: ... and as the settings saved give it, where the picture profile changed it (ScopesAside())
  WithoutProfile m_dvLowLatencyWithout;
  MakeMapping m_dvLowLatencyMake; //!< ... and how it was made (m_dvConvertMake)
  /*!
   * Hades: the depth at which HDR (PQ or HLG) leaves, and such a picture with it, as the driver
   * answers a question about the output in use (ProbeOutputDepth()): its HDR10 depth guard
   * (DVBRIDGE_HDR10_DEEP_COLOR, i915 and amdgpu with the Hades patches), asked in a TEST_ONLY
   * commit, refuses HDR10 below 10 bits, and says in DVBRIDGE_LINK_FORMAT the format and the depth
   * of the configuration it checked (DVBridgeLink.h). Asked once a picture has gone out with its
   * HDR signalling, and again after a change of mode, with another video and when the HDR
   * signalling changes. Nothing is changed for it: the picture goes out as it would without the
   * question. UNANSWERED where the driver has no such guard (NVIDIA) or did not answer. The Dolby
   * Vision page of the player information shows it for a picture rebuilt as HDR10, the overview
   * page for the output.
   */
  enum class DVDepth
  {
    UNKNOWN, //!< not asked (no HDR picture since the output last changed)
    PENDING, //!< to be asked after the next buffer swap
    DEEP, //!< 10 bits per component or more
    EIGHT, //!< fewer than 10: the link does not carry more in this mode, or RGB is chosen
    UNANSWERED,
  };
  std::atomic<DVDepth> m_outDepth{DVDepth::UNKNOWN};
  //! Hades: the depth that nvidia-drm said for the output with HDR on (NV_OUTPUT_BPC), 0 if none
  std::atomic<unsigned int> m_outNvidiaBpc{0};
  unsigned int m_outDepthWaits{0}; //!< swaps that the question has waited for the HDR signalling
  //! the HDR signalling the question is about (render thread: FlipPage() asks again when it changes)
  KODI::UTILS::Eotf m_outDepthEotf{KODI::UTILS::Eotf::TRADITIONAL_SDR};
  //! what the driver said the link carries, with the last answer; not known where it did not say
  DVBRIDGE::LINK::Format m_outLink;
  mutable std::mutex m_outLinkLock;
  void ProbeOutputDepth();
  //! Hades: the depth of HDR10 in the mode in use, asked of i915 and amdgpu in a TEST_ONLY commit
  //! of HDR10 while the GUI is shown alone, for the whole-number multiples of the frame rate
  //! (WholeMultiple.h): only with that setting on and a whitelist; once per mode and display
  void ProbeHdr10DepthAhead();
  //! ... and what ProbeOutputDepth() measured with HDR10 on: kept for the mode, and where the
  //! mode was kept as a whole-number multiple and carries fewer than 10 bits, chosen again
  void WholeMultipleMeasured(const drmModeModeInfo* mode, unsigned int bpc, const char* how);
  int64_t m_hdrAheadCheckedNs{0};
  std::optional<KODI::WINDOWING::WholeMultipleDepthKey> m_hdrAheadTried;
  //! not asked, and nothing known of the link (a change of mode, another video, other signalling)
  void ResetOutputDepth();
  //! Hades (2.0): RGB at 12 bits from buffers of 16-bit components (DeepRgb.h), asked once the depth
  //! question has its answer
  void DeepRgbAsk();
  //! Hades (2.0): whether Kodi dithers HDR into the 8 bits of an Intel link (LinkDither.h), with
  //! each frame on the thread that presents; hdrOut: PQ or HLG leaves on the ordinary output
  void LinkDitherDecide(bool hdrOut);
  std::atomic<bool> m_linkDither{false};
  //! ... and the answer last said in the log (a LINK_DITHER::Why; -1: none yet)
  int m_linkDitherWhy = -1;
  //! Hades: one more transport frame, black, that marks the end of the signal (video/dveos;
  //! DVBRIDGE::EndOfStreamFrame()), in a commit that waits for its flip; said in the log
  void PresentDVEndOfStream();
  //! Hades: ... whether that frame goes before the restoration that comes (DVBRIDGE::
  //! EndOfStreamFrame(): the setting, the transport on the output, not Low-Latency, not sent yet)
  bool DVEndOfStreamWanted() const;
  COutputHandover m_outputHandover;
  std::atomic<bool> m_dvRendererNative{false};
  //! Hades: HDR over the tunnel (Hdr10TunnelWanted()): what the ordinary output sends in a mode,
  //! asked
  //! once (TEST_ONLY) for each mode, and the verdict told last
  std::mutex m_hdr10TunnelLock;
  //! Hades: the guard of the tunnel (HDR10TunnelGuard.h): what its frames cost, the modes where
  //! they did not keep
  //! up (not tried again in this session), and what was told
  KODI::WINDOWING::GBM::HDR10_TUNNEL::CHdr10TunnelGuard m_hdr10TunnelGuard;
  //! Hades (3.0): ... and which of its pictures are packed as they are drawn
  KODI::WINDOWING::GBM::HDR10_TUNNEL::CHdr10TunnelAtOnce m_hdr10TunnelAtOnce;
  //! Hades: a capture (a screenshot, the thumbnail of a bookmark) waits for the frame that is drawn now
  static bool FrameCaptured();
  //! Hades: nothing is drawn over the picture of the frame that is drawn now: no element of the GUI, no
  //! subtitle, and no capture, which needs a picture to read
  bool PictureAlone(bool captured) const;
  std::set<uint64_t> m_hdr10TunnelSlow;
  bool m_hdr10TunnelSlowTold = false;
  bool m_hdr10TunnelNoTimerTold = false;
  void Hdr10TunnelGuardFrame(double gpuMs, bool missed);
  //! ... what the ordinary output sends of HDR10, and what it was asked for: the display, the mode, the
  //! settings that change the answer, and "max bpc"
  std::optional<std::pair<KODI::WINDOWING::WholeMultipleDepthKey, std::optional<uint64_t>>>
      m_hdr10TunnelLinkKey;
  int m_hdr10TunnelLink = 0;
  uint64_t m_hdr10TunnelToldKey = 0;
  int m_hdr10TunnelToldWhy = -1;
  int Hdr10TunnelOrdinaryLink(const drmModeModeInfo& mode);
  std::atomic<bool> m_dvViewKeepsOrdinary{false};
  std::atomic<bool> m_dvSplitKeepsOrdinary{false}; //!< SetDVBridgeSplitKeepsOrdinary()
  std::chrono::steady_clock::time_point m_dvRestoreRetry; //!< last retry of a failed restore
  unsigned int m_dvRestoreFailures = 0; //!< failed restorations in a row (log rate)
  //! Hades: native output left and entered again for a display that lost the link, and what the try
  //! to leave it came to (restored, or refused by the driver)
  HOTPLUG_RELINK::CNativeRelink m_dvNativeRelink;
  //! Hades: native output, or a change of mode for a video, is on its way in or out (LookForLinkAgain())
  bool LinkAgainBusy() const;
  void DVRelinkTried(bool restored);
  //! Hades: the frame that marks the end of the signal went (or was tried) before the restoration
  //! that is pending (PresentDVEndOfStream(), video/dveos)
  bool m_dvEndOfStreamSent = false;
  std::atomic<unsigned int> m_dvOutputRestores{0};
  //! EndDVBridgeAfterVideo(): the restoration waits for the change of mode, until then
  std::atomic<bool> m_dvEndDeferred{false};
  std::chrono::steady_clock::time_point m_dvEndDeferredUntil{};
  //! Hades: SetFullScreen() makes the restoration after the new window (RestoreDVInNewWindow()):
  //! DestroyWindow() leaves it, while this is set
  bool m_dvRestoreInNewWindow = false;
  //! Hades: native output goes on into the mode of the video that takes it next (CDVModeMove):
  //! res is selected, and the next commit carries it. True when that is done.
  bool DVModeMoves(const RESOLUTION_INFO& res);
  //! ... the mode that it moved into is not committed yet
  bool m_dvMovePending = false;
  //! ... the output is kept for a video whose renderer is not configured yet, until then
  std::atomic<bool> m_dvHandOver{false};
  std::chrono::steady_clock::time_point m_dvHandOverUntil{};
  //! Hades: the change of mode for a video that opens goes out with the Dolby Vision signal set up
  //! for it, before its first picture (CDVStartSignal): true when it went out, and the mode with it
  //! (or, where its commit was refused, with the restoration of the ordinary output)
  bool DVStartSignal(const RESOLUTION_INFO& res);
  //! ... nothing of it was committed: the native output that it began is let go without a commit
  void DVStartRelease();
  CDVStartSignal m_dvStart;
  //! ... the output that it set up waits for the video, until its renderer takes it
  //! (SetVideoOutput()), the player stops, or CDVStartSignal::WAIT_MS pass
  std::atomic<bool> m_dvStartWaits{false};
  //! ... when it went out, and whether the first frame of the video and the display back after it
  //! are still to be timed in the log
  std::chrono::steady_clock::time_point m_dvStartAt{};
  bool m_dvStartFirstFrame = false;
  bool m_dvStartReset = false;
  //! Hades: the output of a video is set up: SetVideoOutput() with a picture, and none without one
  //! since (CDVStartSignal)
  bool m_videoOutputUp = false;
  //! Hades: the output of a video went (its renderer ended) and what it made for the conversion of
  //! pictures (libplacebo and its tables, the measurements of HDR10+, the profile of the GPU) is
  //! given back on the render thread, unless another video has begun by then
  std::atomic<bool> m_dvConvertRelease{false};
  /*!
   * Hades: Dolby Vision for the menus (videoscreen.hadesdvmenus, off by default; CDVMenus): while no video
   * plays, each frame that Kodi draws of its GUI goes out in the transport of native output, made PQ at the
   * GUI's white in HDR by the LUTs that compose it over HDR video (CompositeGui()), over black, with static
   * metadata (CDVBridgeGLES::PrepareGraphics(), dvbridge_graphics.h): PresentDVMenus(). The output is captured
   * for them (m_outputHandover) and no renderer draws natively. A native Dolby Vision video takes it over
   * (SetVideoOutput(), DVMenusHandToVideo(); a change of mode for it moves the transport, DVModeMoves()) and
   * gives it back at its end (EndDVBridgeAfterVideo(), DVMenusAfterVideo()); any other video, a change to a
   * mode that cannot carry them, and anything that CDVMenus::Stays() names, end them with a restoration of the
   * ordinary output (EndDVBridge(), which ends them whatever ends native output). Fail closed: a frame that
   * cannot be prepared, packed or committed, or whose flips do not come, ends them, and they are tried again
   * after CDVMenus's wait.
   */
  bool m_dvMenus = false;
  CDVMenus m_dvMenusPolicy;
  bool m_dvMenusShown = false; //!< ... a frame of them reached the display since they started
  unsigned int m_dvMenusFrames = 0; //!< ... frames of them sent, for the log
  unsigned int m_dvMenusHotplugs = 0; //!< ... the hot-plug events of the device when they started
  int m_dvMenusWhite = 0; //!< ... the GUI white (percent) of the metadata of the last frame, 0: none yet
  //! ... the expansion of the SDR video under them asked for with that frame (videoscreen.hadesdvsdrexpand), 0 none
  int m_dvMenusExpand = 0;
  //! ... and where its curve starts and the percent of its rise held back (videoscreen.hadesdvbrighterstart and
  //! videoscreen.hadesdvbrighteramount; 0, 0 at their defaults)
  int m_dvMenusStart = 0;
  int m_dvMenusHeld = 0;
  bool m_dvMenusTarget = false; //!< ... the GUI of this frame is drawn into the GUI's FBO for them
  bool m_dvMenusPrepareFailed = false; //!< ... the frame of this pass could not be prepared
  std::chrono::steady_clock::time_point m_dvMenusAsked{}; //!< ... when CDVMenus::Start() was last asked
  //! ... for the player information: the native video took the output from them (m_dvFromMenus); and they
  //! were in Dolby Vision before the video that plays and it took the output (1) or ended them (2), 0 not
  bool m_dvFromMenus = false;
  std::atomic<int> m_dvMenusVideo{0};
  //! Hades: an SDR video goes out with them (videoscreen.hadesdvsdrvideo, CDVMenus::CarriesSdr()): they carry
  //! one now (SetVideoOutput()); they go out and the setting is on (DVMenusUpdate(), read by SdrInDVMenus() on
  //! any thread); the renderer configured now asked for it (AskDVMenusSdr(), taken by SetVideoOutput())
  std::atomic<bool> m_dvMenusSdr{false};
  std::atomic<bool> m_dvMenusSdrOpen{false};
  bool m_dvMenusSdrAsked = false;
  //! ... the framebuffer of its pictures (10 bits a component), the passes of the GUI (DVMenusUpdate()) that it
  //! was cleared in and drawn in, the framebuffer bound before it, and a framebuffer that could not be made
  CFrameBufferObject m_dvMenusSdrFbo;
  int m_dvMenusSdrFboWidth = 0;
  int m_dvMenusSdrFboHeight = 0;
  uint64_t m_dvMenusSdrPass = 0;
  uint64_t m_dvMenusSdrCleared = 0;
  uint64_t m_dvMenusSdrDrawn = 0;
  GLint m_dvMenusSdrPrevious = 0;
  bool m_dvMenusSdrBound = false;
  bool m_dvMenusSdrFboFailed = false;
  //! ... expanded to HDR (videoscreen.hadesdvsdrexpand, read when it is taken: 1 highlights, 2 and mid-tones, 0 not),
  //! and whether the last frame of them expanded it (the player information, any thread)
  int m_dvMenusSdrExpand = 0;
  int m_dvMenusSdrStart = 0; //!< ... where its curve starts and the percent of its rise held back, read with it
  int m_dvMenusSdrHeld = 0;
  std::atomic<bool> m_dvMenusSdrExpanded{false};
  void DVMenusCarrySdr(const VideoPicture& picture);
  //! ... its picture converted into the frame of the menus, expanded by the curve of expand where not nullptr
  void DVMenusDrawSdrVideo(const dvbridge_graphics_range* expand);
  void DVMenusReleaseSdrFbo();
  //! ... what both ways of an SDR video under the GUI share (the menus in Dolby Vision, and SDR in HDR10): that
  //! framebuffer bound, cleared once in a pass of the GUI, for what whose says; and its picture converted into
  //! target, whose first row is the top of the picture (topFirst) or its last, as the window's
  bool BindSdrVideoFbo(const char* whose);
  void DrawSdrVideoInto(GLuint target, int width, int height, bool topFirst, const dvbridge_graphics_range* expand);
  //! Hades: an SDR video sent in HDR10: what was decided for a video (any thread), whether one goes out so and how
  //! its white is drawn (the thread that draws), and what its picture is, for the player information
  struct SdrAsHdr10Choice
  {
    bool made = false;
    unsigned int video = 0;
    CSdrAsHdr10::Mode mode = CSdrAsHdr10::OFF;
    CSdrAsHdr10::Why why = CSdrAsHdr10::Why::SETTING;
    int start = 0;
    int held = 0;
    double peak = CSdrAsHdr10::PEAK_UNKNOWN;
    bool peakKnown = false;
    bool failed = false;
  };
  SdrAsHdr10Choice SdrAsHdr10Now(unsigned int video);
  //! ... the curve and the white of its picture with the GUI's white at white (percent), for the metadata and for the
  //! shader alike; false where that white is none
  static bool SdrAsHdr10Range(const SdrAsHdr10Choice& choice,
                              int white,
                              dvbridge_graphics_range& range,
                              const char** why);
  void SdrAsHdr10Update();
  std::mutex m_sdrAsHdr10Lock;
  SdrAsHdr10Choice m_sdrAsHdr10Choice; //!< under m_sdrAsHdr10Lock
  //! ... the rates of the videos that the link carried with 8 bits undithered, and the hot-plug events then
  std::vector<int> m_sdrAsHdr10Link8;
  unsigned int m_sdrAsHdr10Link8Hotplugs = 0;
  bool m_sdrAsHdr10 = false;
  SdrAsHdr10Choice m_sdrAsHdr10Taken;
  std::unique_ptr<VideoPicture> m_sdrAsHdr10Source;
  float m_sdrAsHdr10Fps = 0.0f;
  int m_sdrAsHdr10White = 0;
  bool m_sdrAsHdr10FailedTold = false;
  std::atomic<const char*> m_sdrAsHdr10Shown{""};
  //! Hades: turning the setting on is kept only if the user says so (CDVMenusKeep): the first frame
  //! of the menus that reached the display, and the application thread's question
  //! (DVMenusAskKeep())
  CDVMenusKeep m_dvMenusKeep;
  std::chrono::steady_clock::time_point m_dvMenusShownAt{};
  std::chrono::steady_clock::time_point m_dvMenusKeepAt{};
  void DVMenusKeepStep();
  void DVMenusAskKeep();
  //! Hades: the signal that the question is put for, and whether it is for a new signal
  //! (CDVMenusKeep::NewSignal()): DVMenusKeepStep() sets them before it posts DVMenusAskKeep()
  int m_dvMenusKeepSignal = 0;
  bool m_dvMenusKeepForSignal = false;
  //! Hades: videoscreen.hadesdvmenuskept (CDVMenusKeep::Kept(), Refused()), and set (and saved)
  int DVMenusKeptMask() const;
  void DVMenusSetKept(int mask);
  //! Hades: the signal that native output holds the output in, as a bit of CDVMenusKeep (0: none, or
  //! HDR over the tunnel)
  int DVMenusHeldSignalBit() const;
  void DVMenusUpdate();
  CDVMenus::State DVMenusState(bool forStart, bool forSdr = false);
  CDVSdrSelection m_sdrSelection;
  bool CanSelectSdrDV(unsigned int video);
  bool DVMenusSdrPicture(const VideoPicture& picture) const;
  //! Hades: the mapping of Low-Latency for the menus: the display's target (DVLowLatencyTarget()), with the
  //! source of the signal (BT.2020, which the GUI's BT.709 is within); false where it cannot be used
  bool DVMenusLowLatencyMapping(dvbridge_hdr10_mapping* mapping, bool* manual = nullptr) const;
  //! Hades: ... taken for them (DVMenusBegin(), DVMenusAfterVideo()), and given to the bridge where native output
  //! holds the output in Low-Latency with another one (that of the video before them); false where it cannot be
  bool DVMenusTakeLowLatencyMapping();
  bool DVMenusBegin();
  void DVMenusEnd(const char* why, bool failed);
  void DVMenusStop(const char* why) override;
  void Hdr10MenusLeave(const char* why) override;
  bool DVMenusPrepare();
  void PresentDVMenus(bool rendered);
  bool DVMenusAfterVideo();
  void DVMenusHandToVideo();
  /*!
   * Hades: HDR10 for the menus (videoscreen.hadeshdr10menus, off by default; CHdr10Menus): while no video plays,
   * the GUI composed into PQ over black (SetGuiCompositing(), the composite of HDR video), and the display told
   * HDR10 with the static metadata of CHdr10Menus::MetadataOf() (Hdr10MenusSignal(): SetColorimetry() and
   * SetHDR() of CWinSystemGbm with a picture of their own). A video that goes out in HDR10 takes the output from
   * them (Hdr10MenusVideoStarts(), from SetVideoOutput(), SetColorimetry() and SetHDR()), and its renderer that
   * ends gives it back to them (Hdr10MenusAfterVideo(), from SetGuiCompositing(); the SetHDR() and
   * SetColorimetry() without a picture that follow set theirs); any other video, and anything that
   * CHdr10Menus::Stays() names, ends them (Hdr10MenusEnd()). Dolby Vision for the menus comes first
   * (m_dvMenusLetHdr10, DVMenusUpdate()).
   */
  bool m_hdr10Menus = false;
  CHdr10Menus m_hdr10MenusPolicy;
  bool m_hdr10MenusShown = false; //!< ... a frame of them was presented since they started
  std::chrono::steady_clock::time_point m_hdr10MenusShownAt{};
  unsigned int m_hdr10MenusHotplugs = 0; //!< ... the hot-plug events of the device when they started
  //! ... the hot-plug events last seen, and when that count last changed (CHdr10Menus::State::settled)
  unsigned int m_hdr10MenusSeenHotplugs = 0;
  std::chrono::steady_clock::time_point m_hdr10MenusHotplugAt{};
  int m_hdr10MenusWhite = 0; //!< ... the GUI white (percent) of the metadata told, 0: none
  std::chrono::steady_clock::time_point m_hdr10MenusAsked{}; //!< ... when CHdr10Menus::Start() was last asked
  //! ... their picture is being told to the display (Hdr10MenusSignal(): HdrSentAsSdr())
  bool m_hdr10MenusSignalling = false;
  //! ... a video took the output from them and has not set up its HDR signalling yet (SetHDR())
  bool m_hdr10MenusHanded = false;
  //! ... a video's picture of PQ is told to the display now (SetHDR()), and the hot-plug events then
  bool m_hdr10MenusVideoHdr = false;
  unsigned int m_hdr10MenusVideoHotplugs = 0;
  //! ... the renderer of that video ends and gives the output back to them: its SetHDR() without a picture,
  //! which follows its SetGuiCompositing(), sets theirs (dropped with the next frame); and its SetColorimetry()
  //! without a picture keeps theirs
  bool m_hdr10MenusBackPending = false;
  bool m_hdr10MenusBackColour = false;
  //! ... Dolby Vision for the menus gives way to them (CHdr10Menus::GivesWay(), DVMenusUpdate())
  bool m_dvMenusLetHdr10 = false;
  //! ... turning the setting on is kept only if the user says so (CDVMenusKeep, with one signal)
  CDVMenusKeep m_hdr10MenusKeep;
  std::chrono::steady_clock::time_point m_hdr10MenusKeepAt{};
  //! SDR menus use the same BT.709 to BT.2020 conversion as the controls over SDR video.
  bool m_sdrMenus{false};
  bool m_sdrMenusFirst{false};
  bool m_sdrMenusCheck{false};
  std::optional<unsigned int> m_sdrMenusFailed;
  unsigned int m_sdrMenusHotplugs{0};
  CDVMenusKeep m_sdrMenusKeep;
  std::chrono::steady_clock::time_point m_sdrMenusShownAt{};
  void SdrMenusKeepStep();
  void SdrMenusAskKeep();
  void SdrMenusRevert();
  void SdrMenusTry(unsigned int hotplugs);
  void SdrMenusEnd(bool failed = false);
  void SdrMenusCheck();
  void Hdr10MenusUpdate();
  CHdr10Menus::State Hdr10MenusState(bool forStart);
  bool Hdr10MenusDisplay();
  bool Hdr10MenusBegin();
  void Hdr10MenusEnd(const char* why, bool failed);
  bool Hdr10MenusSignal();
  void Hdr10MenusVideoStarts(const VideoPicture& picture);
  bool Hdr10MenusAfterVideo();
  void Hdr10MenusPresented(bool rendered);
  void Hdr10MenusKeepStep();
  void Hdr10MenusAskKeep();
  //! Hades: what native output sets up for itself when it starts (BeginDVBridge()), and what it leaves when it
  //! ends (EndDVBridge(), after its restoration; restored: the ordinary output came back): also where the output
  //! goes from the menus to a video, and from a video back to the menus, without the transport ending
  void DVNativeOutputBegins();
  //! Hades: the content mapping v4.0 of native output, with the peak of the display (when it starts,
  //! and when a picture profile is chosen by hand for the video of now)
  void DVContentMappingRead();

public:
  //! Hades: a picture profile was chosen by hand for the video of now (DVBRIDGE::PictureProfileChanged(),
  //! any thread): what native output read of it when it started is read again with its next frame
  void DVProfileChanged();
  //! Hades (3.0): a value of the picture by hand changed (CWinSystemGbm::OnSettingChanged(), any thread)
  void PictureByHandChanged() override;
  //! Hades: how the picture of the video goes out now (DVBRIDGE::PictureProfileRoute())
  KODI::SETTINGS::PROFILES::COMPARE::Route PictureProfileRoute() const;

private:
  //! Hades: ... that reading, on the render thread (BeginDVBridge()), and the one for a video that
  //! takes over native output which was already held (nextVideo, SetVideoOutput())
  void DVProfileReread(bool nextVideo = false);
  std::atomic<bool> m_dvProfileChanged{false};
  //! Hades: ... and the mappings that Hades made with the video (Dolby Vision as HDR10 or SDR, Low-Latency, a
  //! plain HDR picture), before the next picture that they map: the values that a profile gives, never what
  //! the display was told (MappingWithProfile())
  void ProfileMappingsReread();
  std::atomic<bool> m_profileMappingsChanged{false};
  void DVNativeOutputEnds(bool restored);
  //! Hades: a change of mode for the video that opens (VideoPlayer) is held for the output of that
  //! video (CModeChangeHold, START): it is the one that VideoPlayer told of, and res is that change
  bool HoldsModeForVideo(const RESOLUTION_INFO& res);
  //! Hades: what a change of mode to res carries for the depth of the link (LinkDepth.h): the
  //! video that opens and asked for it, where it did
  LinkContent LinkContentOfMode(const RESOLUTION_INFO& res) override;
  //! Hades: ... STOP: the end of the HDR signalling of a video that stopped waits for the change
  //! of mode that follows (SetVideoOutput() without a picture)
  void HoldEndOfVideo();
  //! Hades: a commit of the ordinary output may be made now (CModeChangeHold::Commits())
  bool ModeHoldCommits();
  bool m_dvFrame = false;
  double m_dvFramePts = DVD_NOPTS_VALUE;
  unsigned int m_tunnelSerial = 0; //!< nonzero for an identified HDR tunnel picture
  unsigned int m_tunnelLastFailed = 0;
  std::optional<std::array<uint8_t, 27>> m_tunnelPacket;
  std::optional<KODI::WINDOWING::HDRLight> m_tunnelLight;
  bool m_dvOverlays = true;
  //! Hades: the debug information of the player was over the picture of the last frame drawn
  //! (SetGuiPassDebug()), taken to be until a frame says otherwise
  bool m_guiPassDebug = true;
  GLint m_dvOverlayFramebuffer = 0;
  GLint m_dvOverlayViewport[4]{};
  bool m_dvOverlayScissor = false;
  //! A Dolby Vision frame has reached the display since the output was last restored
  bool m_dvSignalling = false;
  bool DVBridgeBeginRejected(const char* stage, const std::string& detail = std::string());
  const char* m_dvBeginCode = ""; //!< see DVBeginRejectedCode()
  DVBRIDGE::DiagnosticFailures m_dvBeginFailures;
  unsigned int m_dvFailedFrames = 0;
  std::chrono::steady_clock::duration m_dvShownTime{}; //!< playback shown natively, see DVBridgeFrameShown
  double m_dvLastShownPts = DVD_NOPTS_VALUE;
  std::chrono::steady_clock::time_point m_dvLastShownAt;
  bool m_dvWorked = false; //!< DVOutputWorked() reported for this native output
  double m_dvLastFailedPts = DVD_NOPTS_VALUE;
  std::chrono::steady_clock::time_point m_dvFirstFailedFrame;
  CDVRefusedRun m_dvRefusedRun; //!< Hades: ... and those that the driver refused, by their time
  //! Hades: whether the frames that the kernel takes reach the display (their flips come)
  CDVPresentStall m_dvPresentStall;
  //! ... told of a frame whose commit was taken (plain: it changed nothing but the picture; ahead:
  //! the commit did not wait for its flip); true when native output was ended for it
  bool DVPresentStalled(bool plain, double presentMs, bool ahead);
  //! Presentation statistics of native Dolby Vision output, logged every 10 s and at the end.
  struct DVStats
  {
    unsigned int shown = 0;
    unsigned int notShown = 0;
    unsigned int withGui = 0;
    unsigned int guiInPlace = 0; //!< Hades: ... of them with the GUI composited by the packer
    //! Hades: ... of the frames presented a frame ahead, those whose level 5 block took the box of
    //! what was drawn as measured, and as supposed (DVCoverBox())
    unsigned int coverMeasured = 0;
    unsigned int coverSupposed = 0;
    unsigned int prepared = 0;
    unsigned int flushes = 0;
    unsigned int late = 0; //!< presentations that took more than 1.5 refresh periods
    //! of the frames shown, the refreshes that kept the picture on the screen instead of drawing
    //! it again (KeepDVBridgeFrame())
    unsigned int kept = 0;
    //! Hades: ... of those, kept by a commit of the same picture (CDVRepeatKeep), and the
    //! pictures that were on the screen and were drawn again, by why they were not kept
    unsigned int keptByCommit = 0;
    CDVRepeatKeep::Counts notKept{};
    unsigned int ahead = 0; //!< presentations a frame ahead (see CDVAhead)
    //! ... and of those, the times between the flips of two in a row that the kernel told of:
    //! how many, the longest, and how many over 1.5 refresh periods (a refresh was missed)
    unsigned int flips = 0;
    unsigned int flipsLate = 0;
    double flipGapMaxMs = 0;
    unsigned int fel = 0; //!< presentations with the FEL residual reconstructed
    unsigned int felWithoutLayer = 0; //!< FEL presentations without a reconstructed residual
    //! Hades: presentations of a picture composed by libplacebo's reshaping, not as CCM 001 does
    unsigned int reshaped = 0;
    //! Hades: presentations in the source transport in IPT-PQ-c2, and in the composer's YCbCr
    unsigned int ipt = 0;
    unsigned int ycc = 0;
    unsigned int gpuFrames = 0;
    double gpuSumMs = 0;
    double gpuMaxMs = 0;
    //! of the frames without GUI elements, by the way they were drawn (see CDVPathChoice)
    unsigned int gpuDirectFrames = 0;
    double gpuDirectSumMs = 0;
    unsigned int gpuComposedFrames = 0;
    double gpuComposedSumMs = 0;
    //! frames without GUI elements that drew a picture standing still (see CDVStillPicture)
    unsigned int still = 0;
    //! the lowest and the highest fidelity step-down level of the frames whose GPU time is
    //! known (-1: none)
    int stepLow = -1;
    int stepHigh = -1;
    double prepareSumMs = 0;
    double prepareMaxMs = 0;
    double presentSumMs = 0;
    double presentMaxMs = 0;
    double gapMaxMs = 0;
    //! Hades: the first frames after a seek (VideoSeekShown()), and the longest time from asking for
    //! the seek to its frame: left out of gapMaxMs, late, and the times between flips
    unsigned int seeks = 0;
    double seekMaxMs = 0;
    bool hasLastShown = false;
    std::chrono::steady_clock::time_point start;
    std::chrono::steady_clock::time_point lastShown;
  } m_dvStats;
  void LogDVStats(const char* period);
  std::atomic<unsigned int> m_dvDiscards{0};
  std::atomic<unsigned int> m_dvBaseImportFailures{0}; //!< Hades: DVBaseImportFailed()
  //! GPU time of the Dolby Vision work of a frame, from before PrepareHardware() to after the
  //! pack: GL timestamps (GL_EXT_disjoint_timer_query) read back on a later frame, never waited
  //! for. The queries exist while native output is captured.
  struct DVGpuTimer
  {
    GLuint begin = 0;
    GLuint end = 0;
    bool begun = false;
    bool pending = false;
    bool invalid = false;
    //! the frame had no GUI elements, and its picture did not stand still: its time is one
    //! that the choice of the way takes
    bool measured = false;
    //! ... and was drawn one of the two ways that the choice compares (Hades: a frame that goes out
    //! in the source transport is always drawn directly: its time is one that the
    //! fidelity step-down takes, not the choice of the way)
    bool path = false;
    bool asked = false; //!< ... and was asked for drawn directly
    bool direct = false; //!< ... and was drawn directly
    bool comparing = false; //!< ... while the two ways of drawing its load were being compared
    bool layered = false; //!< the frame had an enhancement layer
    uint64_t load = 0; //!< see CDVFrameLoad
    bool playing = false; //!< its picture did not stand still, with or without GUI elements
    int step = 0; //!< the fidelity step-down level it was drawn at (see DVStepLevel())
    //! Hades: ... and the levels that changed anything for it, once it was drawn (DVStepFrame)
    unsigned int ladder = 0;
    //! Hades: the frame had GUI elements, its picture is one that the bridge can draw above level 0
    //! of the conversion under the GUI (CDVGuiLevel), up to top, and did not stand still: its time
    //! is one that the decision of that level takes ...
    bool gui = false;
    int top = 0;
    //! ... whose level 1 sends the frame converted (a picture in YCbCr without an enhancement
    //! residual: CDVBridgeGLES::GuiConverts())
    bool converts = false;
    int drawn = 0; //!< ... the level it was drawn at (told once it is packed)
    //! ... and the pace it was presented at (told once it is presented: paced)
    CDVStepDown::Pace pace = CDVStepDown::Pace::PENDING;
    bool paced = false;
    //! the frame had no GUI elements (subtitles or not), and its picture did not stand still
    bool guiFree = false;
    //! Hades: the fidelity step-down level of the frames without GUI elements of its format (the
    //! level it was drawn at but where CDVGuiStep drew a frame with GUI elements below it), and
    //! whether its time is one that CDVGuiStep takes: it had GUI elements, its picture did not
    //! stand still, and its ladder has a level below that one
    int base = 0;
    bool guiStep = false;
    //! Hades (V11): the frame was drawn with the upscaler: its time is the upscaler's (m_upscaleStats), none
    //! of the step-down's
    bool upscaled = false;
    //! Hades (3.0): how a frame of the film was drawn (HADES_SCOPES::FrameTimed()); none: its time says nothing of them
    std::optional<HADES_SCOPES::FilmFrame> film;
  };
  std::array<DVGpuTimer, 4> m_dvGpuTimers{};
  std::optional<HADES_SCOPES::FilmFrame> m_dvFilmFrame; //!< ... of the frame that is drawn (DVFilmFrame())
  //! ... told before DVGpuTimerTag(). \param alone nothing is over the picture
  void DVFilmFrame(bool plays, bool alone);
  //! The way to draw frames without GUI elements, for frames without (0) and with (1) an
  //! enhancement layer. Kept across videos: it depends on the GPU and on the kind of stream. (A
  //! native output whose settings make other work of its frames measures on a copy, see
  //! DVLearnBegin().)
  CDVLearned<CDVPathChoice> m_dvPath;
  //! Hades: the expert settings of native output (CDVEngineSettings), read when it starts
  //! (DVEngineRead()), and what the log was last told of them
  CDVEngineSettings m_dvEngine;
  CDVEngineSettings m_dvEngineLogged;
  bool m_dvEngineTold = false;
  void DVEngineRead();
  //! The automatic choices begin this native output: with the way of drawing that the settings
  //! give, and on copies of what they know where what they find is not to be kept. Once an output,
  //! with its first frame (after DVPathRecall(), so that a copy holds what was recalled).
  void DVLearnBegin();
  bool m_dvLearnBegun = false;
  //! What tells the loads of the frames of each kind apart, in this video
  std::array<CDVFrameLoad, 2> m_dvPathLoad{};
  //! The last frame that had a picture of its enhancement layer, and metadata that reconstructs
  //! residuals with it, was drawn without them (the picture could not be used). The next one
  //! is taken to be like it.
  bool m_dvResidualLost = false;
  //! Tells the frames that draw a picture again because the video stands still
  CDVStillPicture m_dvStill;
  //! Whether frames are presented a frame ahead. Kept across videos, as the ways of drawing.
  CDVAhead m_dvAhead;
  //! the settings (m_dvEngine), taken for this native output with its first frame presented ...
  CDVAhead::Mode m_dvAheadMode = CDVAhead::Mode::NEEDED;
  bool m_dvAheadModeRead = false; //!< ... in a transport mode (DVAheadWanted())
  bool m_dvAheadMissesTold = false; //!< ... nvidia-drm's rule told in the log (DVAheadWanted())
  //! The commit of the last frame did not wait for its flip, which is not known to have come
  bool m_dvAheadPending = false;
  bool m_dvAheadLost = false; //!< ... and did not come when it was waited for (told once)
  bool m_dvAheadShown = false; //!< the last frame was presented a frame ahead
  //! Hades: what the last frame timed while the video played had over it (1: GUI elements, 0:
  //! nothing, -1: none timed yet in this native output), and the seeks counted until then
  //! (m_dvStepSeeks): for CDVAhead::Changed() and Seeked()
  int m_dvAheadGui = -1;
  unsigned int m_dvAheadSeeksSeen = 0;
  std::atomic<float> m_dvAheadLatencyMs{0.0f}; //!< see GetFrameLatencyAdjustment()
  //! When the frame before the last one was flipped, by the kernel's clock (0: not known)
  int64_t m_dvAheadLastFlipNs = 0;
  //! ... and how many refreshes since then a picture was kept on the screen in place of a frame
  //! presented a frame ahead (KeepDVBridgeFrame()): the time between two flips that they make
  //! longer is not lateness
  unsigned int m_dvAheadRepeats = 0;
  //! Neither is known any more
  void DVAheadForgetFlip()
  {
    m_dvAheadLastFlipNs = 0;
    m_dvAheadRepeats = 0;
  }

  //! Hades: what tells whether the picture that a frame draws, and how, is the one on the screen
  //! (see KeepDVBridgeFrame())
  struct DVPicture
  {
    bool valid = false;
    unsigned int serial = 0; //!< CPictureBuffer::doviSerial
    int upscaler = 0;
    bool tooSmall = false;
    dvbridge_geometry geometry{};
    bool layered = false; //!< with an enhancement picture
    //! without GUI elements, overlays or a capture, and so drawn the way that was asked for:
    //! directly when it was (allowPacked)
    bool clean = false;
    bool allowPacked = false;
    //! the fidelity step-down level it is drawn at (m_dvStepLevel): another level draws other
    //! bytes
    int step = 0;
  };
  DVPicture m_dvShown; //!< the frame that the last presentation put on the screen, if it did
  DVPicture m_dvPrepared; //!< the frame prepared this pass, which becomes that when presented
  bool m_dvRepeat = false; //!< this pass keeps the picture on the screen (RenderDVBridge())
  //! videoscreen.hadesdvkeeprepeats with video/dvkeeprepeats, read for each native output
  bool m_dvKeepRepeats = true;
  //! Hades: how a kept picture is paced (vblanks, or a commit), and what is known of the vblanks
  CDVRepeatKeep m_dvKeep;
  //! ... a picture on the screen is drawn again: why, for the log
  void DVRepeatDrawn(const DVPicture& frame);
  //! A picture kept on the screen in place of a frame presented a frame ahead: that commit would
  //! have been flipped with this refresh (the vblank sequence of the CRTC), and the commit that
  //! follows waits for it, as it would wait for that flip
  bool m_dvRepeatFlipPending = false;
  uint32_t m_dvRepeatFlip = 0;
  //! Whether the picture on the screen is the one this frame would draw, the same way
  bool DVKeepsPicture(const DVPicture& frame) const;
  //! Instead of presenting a frame: the picture on the screen stays there, and the loop is paced
  //! as the commit of that frame would pace it
  void KeepDVBridgeFrame();
  //! Wait for a vblank of the CRTC (absolute: until that sequence; else that many from now; 0
  //! returns the current one); reached: the sequence of the vblank waited for
  bool WaitDVBridgeVBlank(bool absolute, uint32_t sequence, uint32_t& reached) const;
  //! Whether this frame is to be presented a frame ahead
  bool DVAheadWanted();
  //! After the buffer swap: the fence of the GPU work of the frame, handed to the commit.
  //! \return whether there is one
  bool DVAheadFence();
  //! The flip of a frame that was presented a frame ahead was told, with its time
  void DVAheadFlipped(int64_t ns);
  //! After the commit
  void DVAheadEnd(bool presented, const DVFlip& flip);
  //! A frame could not be presented a frame ahead, and was or will be presented the other way
  void DVAheadFailed(const char* what, bool forGood = false);
  //! Hades: a frame presented the way that waits that tells whether such frames miss their refresh
  //! (CDVAhead::PresentedWaiting()), and whether it missed its own
  void DVAheadWaited(bool late, double periodMs);
  //! Hades: when the flips of the frames come against the player's clock, per way (CPresentLag):
  //! the frame chosen last (VideoFrameChosen()) ...
  std::atomic<int64_t> m_lagChosenNs{0};
  std::atomic<uint64_t> m_lagChosenSerial{0};
  uint64_t m_lagTakenSerial = 0;
  //! ... taken by the pass that presents it: its time by the clock, 0 when no frame was chosen
  //! for this pass (a repeat of the picture, the GUI)
  int64_t TakeChosenFrame()
  {
    const uint64_t serial = m_lagChosenSerial.load();
    if (serial == m_lagTakenSerial)
      return 0;
    m_lagTakenSerial = serial;
    return m_lagChosenNs.load();
  }
  int64_t m_lagFrameNs = 0; //!< ... of the frame of this pass
  //! Hades: ... and when its sound is played (VideoFrameChosen()): the A/V offset of each way, the
  //! same counts against the sound, with the frame ahead and the commit of the ordinary output
  //! whose flips are to come
  std::atomic<int64_t> m_lagChosenSoundNs{0};
  int64_t m_lagFrameSoundNs = 0;
  //! Hades: ... with the settings that move it (VideoFrameChosen()), as they are for the frame chosen
  //! last: they change only as the user changes them
  std::atomic<double> m_lagChosenAudioOffsetMs{0.0};
  std::atomic<double> m_lagChosenLatencyMs{0.0};
  CPresentLag::AvSettings ChosenAvSettings() const
  {
    return {m_lagChosenAudioOffsetMs.load(), m_lagChosenLatencyMs.load()};
  }
  //! Hades: ... and by Kodi's display latency alone (VideoFrameChosen()), for CMeasuredLatency: of
  //! the frame of this pass, the frame presented a frame ahead and the commit of the ordinary
  //! output whose flips are to come
  std::atomic<int64_t> m_lagChosenModelNs{0};
  int64_t m_lagFrameModelNs = 0;
  int64_t m_dvModelAheadNs = 0;
  int64_t m_videoModelPendingNs = 0;
  //! Hades: the flips against Kodi's display latency, per way (CMeasuredLatency), the name of the
  //! GPU, mode and way each was measured for, and what is kept of it (CLatencyMemory: the setting)
  CMeasuredLatency m_measured;
  std::array<std::string, static_cast<size_t>(CMeasuredLatency::Way::COUNT)> m_measuredName;
  std::array<unsigned long long, static_cast<size_t>(CMeasuredLatency::Way::COUNT)>
      m_measuredJudged{};
  //! ... why the frames of a way, enough of them, did not give a clear verdict (told when the
  //! video ends, if they never did)
  std::array<const char*, static_cast<size_t>(CMeasuredLatency::Way::COUNT)> m_measuredUnclear{};
  std::chrono::steady_clock::time_point m_measuredJudgedAt;
  std::map<std::string, int> m_latencyPending; //!< verdicts to keep at the next commit
  std::set<std::string> m_latencyTold; //!< told in this video
  std::string m_latencyMemory;
  bool m_latencyMemoryRead = false;
  uint64_t m_latencyKey = 0; //!< the GPU, driver and build (DVPathKey())
  bool m_latencyKeyRead = false;
  //! ... whether "Picture in step with its sound" is on, as it was at the last commit (read first
  //! when it is first needed: LatencyOn())
  bool m_latencyOn = true;
  bool m_latencyOnRead = false;
  bool LatencyOn();
  std::string m_latencyAppliedName; //!< what the correction taken last was for ...
  int m_latencyApplied = 0; //!< ... and how many periods
  bool m_latencyAround = false; //!< ... without the clock sync: half a period less (told)
  //! ... and, for the render manager's call at every frame, the mode and way it last asked for and
  //! their name
  struct LatencyCache
  {
    uint32_t clock = 0, htotal = 0, vtotal = 0, hdisplay = 0, vdisplay = 0, flags = 0;
    int way = -1;
    std::string name;
  } m_latencyCache;
  CMeasuredLatency::Way MeasuredWay() const;
  std::string MeasuredName(CMeasuredLatency::Way way);
  std::string MeasuredWhere(CMeasuredLatency::Way way) const;
  const std::string& LatencyMemory();
  void MeasuredAdd(CMeasuredLatency::Way way, int64_t modelNs, int64_t flipNs);
  void MeasuredJudge(bool now);
  CPresentLag m_dvAv;
  int64_t m_dvAvAheadNs = 0;
  CPresentLag m_videoAv;
  int64_t m_videoAvPendingNs = 0;
  //! Hades: the A/V offset for the player information, in ms and without the settings of the user: of
  //! the last span of m_dvAv or m_videoAv that was counted whole (KeepAvOffset()), forgotten with a new
  //! video; and what it says now, from the span under way where that has enough frames
  std::optional<double> m_avOffsetMs;
  void KeepAvOffset(const CPresentLag& av);
  std::optional<double> AvOffsetMs() const;
  //! Hades: when the seek was asked for that the frame chosen last ends (VideoSeekShown()), and
  //! that the frame of this pass ends (0: none), and whether the frame presented a frame ahead whose
  //! flip is to come ended one (DVAheadFlipped())
  int64_t m_seekShownNs = 0;
  int64_t m_passSeekNs = 0;
  bool m_dvAheadFlipSeek = false;
  CPresentLag m_dvLag; //!< ... of native output, for the line of every 10 s
  int64_t m_dvLagAheadNs = 0; //!< ... of the frame presented a frame ahead whose flip is to come
  CPresentLag m_videoLag; //!< ... of the ordinary output while a video plays, a line a minute
  int64_t m_videoLagPendingNs = 0; //!< ... of the frame of its last commit, whose flip is to come
  std::chrono::steady_clock::time_point m_videoLagSince;
  //! ... and the line of the ordinary output, once a minute while there is something to tell
  //! \param ended the video they are of has ended or another began: what there is of it is said now
  void VideoLagReport(bool ended = false);
  //! Hades: the fidelity step-down level of the next native Dolby Vision frame (see
  //! dvbridge_render_set_step()), of that kind of stream and that format (see CDVFrameLoad; 0: not
  //! known), with those levels that change anything for it: the one that the setting or
  //! advancedsettings.xml sets (video/dvstepdown) as the frame takes it (CDVStepDown::Effective()),
  //! else the one that Kodi chooses for the format where the GPU cannot keep up with it
  //! (CDVStepDown), unless the setting keeps the faithful picture (0)
  int DVStepLevel(bool layered, uint64_t format, unsigned int ladder);
  //! ... and whether the frames of that format are timed for it
  bool DVStepTimes(uint64_t format) const;
  int m_dvStepLevel = 0; //!< of the last frame that was prepared
  //! Hades: ... and the level of the frames without GUI elements of its format (CDVStepDown):
  //! m_dvStepLevel but for a frame with GUI elements that CDVGuiStep draws below it
  int m_dvStepBase = 0;
  int m_dvStepForced = -1; //!< the settings, read for ...
  bool m_dvStepAuto = true; //!< (videoscreen.hadesdvstepmode) ...
  bool m_dvStepRead = false; //!< ... this native output
  //! Hades (3.0): where the film of native output is with a shape of the user's screen set (Layer::fit); any thread reads it
  std::atomic<SCREEN_SHAPE::NativeFit> m_dvFit{SCREEN_SHAPE::NativeFit::NONE};
  CNativeFit m_dvSmaller; //!< ... and whether the GPU keeps up with one made smaller for it
  bool m_dvStepLogged = false; //!< a forced level was told in the log
  bool m_dvStepOffLogged = false; //!< ... and that the setting keeps the faithful picture
  //! The levels that Kodi chooses, for frames without (0) and with (1) an enhancement layer. Kept
  //! across videos, as the ways of drawing (and, as they are, on a copy: DVLearnBegin()).
  CDVLearned<CDVStepDown> m_dvStep;
  //! Seeks, changes of stream and decoder resets (DVBridgeDiscarded()), and how many were seen
  std::atomic<unsigned int> m_dvStepSeeks{0};
  // Hades: the light of the film as it has played, and the level 1 (min, max, avg) of the last picture
  // of Dolby Vision that went out converted to HDR10 or SDR
  KODI::DOVI::CL1Seen m_lightSeen;
  std::chrono::steady_clock::time_point m_lightDrawn;
  std::array<int, 3> m_convertLight{-1, -1, -1};
  unsigned int m_convertLightSerial = 0;
  unsigned int m_dvStepSeeksSeen = 0;
  //! A frame, as CDVStepDown is told of its presentation
  struct DVStepFrame
  {
    bool valid = false;
    bool layered = false;
    uint64_t format = 0; //!< its load, as it turned out to be
    int level = 0;
    //! Hades: the step-down levels that changed anything for it, once it was drawn (the
    //! transport it went out in): what it counts for (CDVStepDown::Presented())
    unsigned int ladder = 0;
    bool measured = false; //!< without GUI elements, its picture not standing still
    //! Hades: with GUI elements, as DVGpuTimer::gui, and the level of the conversion under the GUI
    //! it was drawn at: what CDVGuiLevel::Presented() is told
    bool gui = false;
    int drawn = 0;
    //! Hades: the level of the frames without GUI elements of its format, and whether it is a frame
    //! that CDVGuiStep::Presented() is told of (as DVGpuTimer::guiStep)
    int base = 0;
    bool guiStep = false;
  };
  DVStepFrame m_dvStepFrame; //!< the frame prepared this pass
  DVStepFrame m_dvStepFlipFrame; //!< the last one presented a frame ahead, whose flip is to come
  //! How frames are presented, as CDVStepDown takes it
  CDVStepDown::Pace DVStepPace() const;
  //! A frame was presented, and whether it came with its refresh is known
  void DVStepPresented(const DVStepFrame& frame, bool late, CDVStepDown::Pace pace);
  //! Log a change of level and why, and keep what is known
  void DVStepReport(const CDVStepDown::Step& step, bool layered, uint64_t format);
  //! Keep what has been found of the levels for later sessions
  void DVStepRemember();
  //! Hades: the level of the conversion of the pixels drawn over a profile 5 picture in frames with
  //! GUI elements (CDVGuiLevel), by picture format, step-down level and refresh period, where Kodi
  //! chooses the fidelity (as m_dvStep). Kept across videos; its targets are freed when no format
  //! is above level 0, and when native output ends.
  CDVGuiLevel m_dvGuiLevel;
  //! The level the last frame packed was drawn at (for the player information)
  int m_dvGuiDrawn = 0;
  //! Log a change of it, for the frames of that format and step-down level
  void DVGuiLevelReport(const CDVGuiLevel::Step& step, uint64_t format, int level, bool converts);
  //! Hades: the fidelity step-down level of frames with GUI elements over the picture, where those
  //! frames do not keep up at the level of the frames without them (CDVGuiStep), by picture
  //! format, that level, ladder and refresh period, where Kodi chooses the fidelity (as m_dvStep).
  //! Kept across videos.
  CDVGuiStep m_dvGuiStep;
  //! Log a change of it, for the frames with GUI elements of that format
  void DVGuiStepReport(const CDVGuiStep::Step& step, uint64_t format);
  //! The timer of the frame packed this pass (-1: none), which is told the pace it is presented at
  int m_dvGpuTimerFrame = -1;
  void DVGpuTimerPaced(CDVStepDown::Pace pace);
  //! How the last frame without GUI elements of this native output was drawn: directly (1),
  //! composed (0), none yet (-1). For the player information, which is a GUI element itself:
  //! the frames with GUI elements are always composed
  int m_dvPlainDirect = -1;

  //! Hades: the GPU programs of the ways this native output can draw its frames are made ready
  //! with its first frame (video/dvwarmup; CDVBridgeGLES::Warm()): done, or not to be done
  bool m_dvWarmed = false;
  //! ... within this much time
  static constexpr double DV_WARM_BUDGET_MS = 1000.0;
  //! Work that is not the frame's own went to the GPU before the next frame that is drawn (the
  //! warm-up, a check): when that frame is presented says nothing of whether the frames keep up
  //! (CDVStepDown is not told). Its GPU time is its own: that work comes before the timer begins.
  bool m_dvExtraWork = false;

  //! Hades: the check of the bytes of native output (video/dvverify; CDVVerify). Which refreshes
  //! are checked, read for each native output
  CDVVerify m_dvVerify;
  bool m_dvVerifyRead = false;
  //! A check of a refresh: why, and what it was of (for its result in the log)
  struct DVVerifyCheck
  {
    CDVVerify::Why why = CDVVerify::Why::NONE;
    unsigned int number = 0; //!< of the native output, from 1
    bool direct = false;
    bool kept = false;
    bool residual = false;
    bool bars = false;
    int level = 0;
    double pts = 0;
  };
  //! The check of the frame drawn this pass, whose transport is compared once it is packed
  DVVerifyCheck m_dvVerifyFrame;
  bool m_dvVerifyPending = false;
  //! The checks whose results are not back, by their tag (CDVBridgeGLES::VerifyCompare())
  std::array<DVVerifyCheck, DVBRIDGE_VERIFY_SLOTS> m_dvVerifyWaiting{};
  //! The transport on the screen is the one the check copied last, and how its frame was drawn
  bool m_dvVerifyShownCopied = false;
  bool m_dvVerifyShownDirect = false;
  //! Of this native output: identical, differing, without a result
  unsigned int m_dvVerifyIdentical = 0;
  unsigned int m_dvVerifyDiffering = 0;
  unsigned int m_dvVerifyLost = 0;
  //! Whether the check is on for this native output (made, when it is, at its first frame)
  bool DVVerifyOn();
  //! The check of a refresh, before it is drawn: whether it is taken
  bool DVVerifyTake(
      bool kept, bool clean, bool direct, bool residual, bool bars, double pts, bool source);
  //! The results that are back are logged (waiting for each up to timeoutMs)
  void DVVerifyCollect(unsigned int timeoutMs);
  //! A comparison was made of the check of this refresh
  void DVVerifyCompared(const DVVerifyCheck& check);
  //! The end of the native output: the results, the summary, and what the check took given back
  void DVVerifyEnd();
  //! Hades: something was drawn over the picture of this frame (the GUI, subtitles): see
  //! PresentRender()
  bool m_dvDrawnOver = false;
  //! Hades: ... what, for the level 5 block of a frame presented a frame ahead (DVCoverBox()): the GUI
  //! texture was composited over it (by Kodi or by the packer); PQ subtitles were drawn into it, within
  //! m_dvOverlayBox of the raster; none were (the call drew nothing)
  bool m_dvGuiOver = false;
  bool m_dvOverlaysOver = false;
  bool m_dvOverlaysEmpty = false;
  std::array<int, 4> m_dvOverlayBox{};
  //! Hades: the box of the raster that the GUI texture of content m_coverGen draws into, from its tile
  //! mask read back without waiting (an instance of its own: dvbridge_guimask_raster_box()), the last
  //! one back in this native output (m_coverKnown); a mask asked for and not back (m_coverPending), and
  //! one asked for in an output that has ended since (m_coverStale)
  struct dvbridge_guimask* m_coverMask{nullptr};
  bool m_coverPending{false};
  bool m_coverStale{false};
  bool m_coverKnown{false};
  bool m_coverFailed{false};
  unsigned m_coverGen{0};
  int m_coverWidth{0};
  int m_coverHeight{0};
  std::array<int, 4> m_coverBox{};
  std::vector<uint8_t> m_coverTiles;
  //! ... the mask polled, and asked for the GUI of this frame where wanted and not had
  void DVCoverMaskUpdate(bool wanted);
  //! ... the box of what is drawn over the picture of this frame (x0, y0, x1, y1 of the raster, rows
  //! from the top); true where it is supposed: the mask of this GUI is not back yet (the box measured
  //! last in this output, or the whole raster before any)
  bool DVCoverBox(std::array<int, 4>& box);
  void DVGpuTimerTag(bool measured,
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
                     bool upscaled = false);
  //! A frame was drawn whose GPU time is not known (see CDVPathChoice::Untimed())
  void DVPathUntimed(bool measured, bool layered, uint64_t load);
  //! Log what a measurement decided for the frames of a load, if anything
  void DVPathReport(const CDVPathChoice::Verdict& verdict,
                    bool layered,
                    uint64_t load,
                    double periodMs);
  //! What earlier sessions found with this GPU, driver and build has been asked for
  bool m_dvPathRecalled = false;
  bool m_dvPathNamed = false; //!< ... and there is a name to keep things under
  uint64_t m_dvPathKey = 0; //!< names this GPU, driver and build (see DVPathKey())
  uint64_t m_dvPathGpu =
      0; //!< ... and this GPU in any driver or build (DVPathGpu(), CDVPathMemory::Prior())
  //! Take what an earlier session found (once in a session, with the first Dolby Vision frame)
  void DVPathRecall();
  //! Keep what has been confirmed for later sessions
  void DVPathRemember();
  double DVRefreshPeriodMs() const;
  unsigned int m_dvGpuTimerIndex = 0;
  bool m_dvGpuTimerChecked = false;
  bool m_dvGpuTimerLogged = false;
  PFNGLGENQUERIESEXTPROC m_glGenQueriesEXT = nullptr;
  PFNGLDELETEQUERIESEXTPROC m_glDeleteQueriesEXT = nullptr;
  PFNGLQUERYCOUNTEREXTPROC m_glQueryCounterEXT = nullptr;
  PFNGLGETQUERYOBJECTUIVEXTPROC m_glGetQueryObjectuivEXT = nullptr;
  PFNGLGETQUERYOBJECTUI64VEXTPROC m_glGetQueryObjectui64vEXT = nullptr;
  void DVGpuTimerMark(bool begin);
  void DVGpuTimerCollect();
  //! Hades: GL_GPU_DISJOINT_EXT, read once a frame (PresentRender()), and the readers of GPU times of the window
  //! system: native Dolby Vision and its passes, Dolby Vision rebuilt, HDR10 adapted, the passes of the conversion
  //! bridge
  CGpuDisjoint m_gpuDisjoint;
  CGpuDisjoint::Reader m_dvDisjoint;
  CGpuDisjoint::Reader m_dvPassesDisjoint;
  CGpuDisjoint::Reader m_convDisjoint;
  CGpuDisjoint::Reader m_hdr10AdaptDisjoint;
  CGpuDisjoint::Reader m_convPassesDisjoint;
  void DVGpuTimerReset();
  //! The last complete 10-s window of DVStats, for the player information.
  struct DVWindow
  {
    bool valid = false;
    unsigned int shown = 0;
    unsigned int notShown = 0;
    double gapMaxMs = 0;
    unsigned int l1Changes = 0;
    unsigned int fel = 0;
    unsigned int felWithoutLayer = 0;
    double gpuMs = -1; //!< average GPU time of a frame (-1: none was timed)
    //! Hades: ... of the frames of the film alone, without menus or this information over them: of the
    //! last span that had some, as with the page open there are none
    double gpuFilmMs = -1;
    //! Hades: the pictures not shown in the span before this one
    unsigned int notShownBefore = 0;
    double periodMs = 0; //!< the refresh period then
    //! Hades: the passes that took the most GPU time, where they are timed (CDVPassTimes::Compact())
    std::string passes;
  } m_dvLastWindow;
  //! Publish what native Dolby Vision output is doing as hades.dv.* properties of the Home
  //! window (read by the player information dialog), at most twice a second unless forced.
  //! The regular frame pass also services the detail readers and the dialog.
  //! A new reader after an idle period can request an immediate first update.
  void PublishDVInfo(bool force);
  //! Hades: what the display declares, for every skin (hades.tv.*), where it changed (with
  //! PublishDVInfo())
  void PublishDisplayDeclares();
  //! Hades: what the display is sent (hades.out.hdrtype: dolbyvision, hdr10plus, hdr10, hlg, sdr;
  //! empty where the driver does not say), from the blob of HDR_OUTPUT_METADATA that the driver
  //! holds (ReadOutputEotf()), not from what Kodi asked for
  std::string OutputHDRType(bool nativeDV, bool convertedPlus);
  std::chrono::steady_clock::time_point m_dvPublishTime;
  std::map<std::string, std::string> m_dvPublished;
  //! Hades: tells the mode of a video once, a little after it has started
  //! (videoscreen.hadesplaybackmode, KODI::UTILS::CPlaybackModeAnnouncer)
  KODI::UTILS::CPlaybackModeAnnouncer m_modeAnnouncer;
  void AnnouncePlaybackMode(const std::map<std::string, std::string>& info);
  //! ... and the playbacks that began (PlaybackAVStarted()), by which it knows a video that begins
  std::atomic<unsigned int> m_playbackStarts{0};
#endif
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
