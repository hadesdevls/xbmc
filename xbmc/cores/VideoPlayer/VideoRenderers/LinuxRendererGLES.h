/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "windowing/HDRFrame.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "system_gl.h"

#include "BaseRenderer.h"
#include "ChromaStepDown.h"
#include "windowing/gbm/GpuDisjoint.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoSettings.h"
#include "FrameBufferObject.h"
#include "guilib/Shader.h"
#include "RenderFlags.h"
#include "RenderInfo.h"
#include "RepeatedPictureGLES.h"
#include "VideoShaders/Lut3dGLES.h"
#include "windowing/GraphicContext.h"

extern "C" {
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixdesc.h>
}

// Hades: subtitles in the black bars (the measurement of the bars)
#include "SubtitleBarsGLES.h"

#ifdef HAVE_DVBRIDGE
#include "DVBridgeGLES.h"
#include "PictureExtras.h"
#include "PictureExtrasGLES.h"
#include "UpscalerChoice.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "utils/DVBridgeDiagnosticState.h"

struct dvbridge_geometry;
struct dvbridge_gl_plane;
struct dvbridge_plain;
struct dvbridge_plain_hdr10plus;
namespace HADES_SCOPES
{
struct InputSource;
}
#endif

class CRenderSystemGLES;

class CTexture;
namespace Shaders
{
namespace GLES
{
class BaseYUV2RGBGLSLShader;
class BaseVideoFilterShader;
}
} // namespace Shaders

enum RenderMethod
{
  RENDER_GLSL = 0x01,
  RENDER_CUSTOM = 0x02,
};

enum RenderQuality
{
  RQ_LOW = 1,
  RQ_SINGLEPASS,
  RQ_MULTIPASS,
  RQ_SOFTWARE
};

class CEvent;

class CLinuxRendererGLES : public CBaseRenderer
{
public:
  CLinuxRendererGLES();
  ~CLinuxRendererGLES() override;

  // Registration
  static CBaseRenderer* Create(CVideoBuffer *buffer);
  static bool Register();

  // Player functions
  bool Configure(const VideoPicture& picture, float fps, unsigned int orientation) override;
  bool IsConfigured() override { return m_bConfigured; }
  void AddVideoPicture(const VideoPicture& picture, int index) override;
  void UnInit() override;
  bool Flush(bool saveBuffers) override;
  void SetBufferSize(int numBuffers) override { m_NumYUVBuffers = numBuffers; }
  bool IsGuiLayer() override;
  bool UnderGuiComposite() override;
  bool VideoBypassesFramebuffer() override { return false; }
  bool CheckingBars(float first, float end) const override
  {
    return m_barsMeasure.Checking(SubtitleBarsTop(), SubtitleBars(),
                                  {0, m_sourceRect.y1, 0, m_sourceRect.y2},
                                  {0, m_destRect.y1, 0, m_destRect.y2}, {0, first, 0, end});
  }
  double MasteringPeak() const override;
  void ReleaseBuffer(int idx) override;
  void RenderUpdate(int index, int index2, bool clear, unsigned int flags, unsigned int alpha) override;
  void Update() override;
  CRenderInfo GetRenderInfo() override;
  bool ConfigChanged(const VideoPicture& picture) override;
  bool SupportsLiveHDRMetadata() const override;

  // Feature support
  bool SupportsMultiPassRendering() override;
  bool Supports(ERENDERFEATURE feature) const override;
  bool Supports(ESCALINGMETHOD method) const override;

  // Hades: the frame of the video at its own size (VideoFrameCapture.h)
  bool CanCaptureVideoOwnSize() const override;
  bool CaptureVideoOwnSize(KODI::RENDERING::CAPTURE::CaptureResult& result,
                           std::string& how) override;

  // Hades: the gamut of its SDR picture, where it is drawn into a wide one (SdrWideConfigure()): an
  // SDR video of BT.2020 in BT.2020, an HDR one mapped to SDR in the container asked for (and an SDR
  // video in the one that videoscreen.hadessdrgamut asks for)
  int SdrGamutOut() const override
  {
    return m_passthroughHDR || !m_sdrWide            ? 0
           : m_sdrWideMapped || m_sdrWidePlain ? m_sdrContainer
                                                     : 1;
  }

protected:
  // Returns 0 if scaling is below hqscalers threshold.
  // Otherwise returns the scale factor: < 1.0 = downscale, > 1.0 = upscale.
  float ScalingAboveThreshold() const;
  //! Hades: that threshold, in %: what the picture profile of the video gives, else the setting
  int ScalersFrom() const;
  static const int FIELD_FULL{0};
  static const int FIELD_TOP{1};
  static const int FIELD_BOT{2};

  virtual bool Render(unsigned int flags, int index);
  void DrawFrame(unsigned int flags, int index, bool clear);
  virtual void RenderUpdateVideo(bool clear, unsigned int flags = 0, unsigned int alpha = 255);

  int NextYUVTexture();
  virtual bool ValidateRenderTarget();
  //! Hades: subtitles in the black bars (SubtitleBars.h): the luma of the picture in the slot index,
  //! about to be drawn, measured where the setting is on (twice a second at most, SubtitleBarsGLES.h)
  void SubtitleBarsTick(int index);
  KODI::SUBTITLES::BARS::CBarsMeasureGLES m_barsMeasure;
  std::chrono::steady_clock::time_point m_barsSettingRead{};
  bool m_barsForPlayback = false; //!< requested by subtitles or the projector
  //! Hades: says in kodi.log which settings change the picture of this video from the film
  //! (settings/PictureDefaults.h): nativeDV, it goes out as Dolby Vision; dvAsHdr10, a Dolby Vision
  //! video rebuilt as HDR10
  void LogPictureSettings(const VideoPicture& picture,
                          bool nativeDV,
                          bool dvAsHdr10,
                          bool asSdr = false);
  virtual void LoadShaders(int field=FIELD_FULL);
  virtual void ReleaseShaders();
  void SetTextureFilter(GLenum method);
  void UpdateVideoFilter();
  void CheckVideoParameters(int index);
  AVColorPrimaries GetSrcPrimaries(AVColorPrimaries srcPrimaries, unsigned int width, unsigned int height);

  // textures
  virtual bool UploadTexture(int index);
  virtual void DeleteTexture(int index);
  virtual bool CreateTexture(int index);

  bool UploadPlanarYUVTexture(int index);
  //! Hades: the same textures, from two views that are still apart (KODI::HALVES); false where
  //! they cannot be made so
  bool UploadHalves(int index, const VideoHalves& halves);
  void DeletePlanarYUVTexture(int index);
  bool CreatePlanarYUVTexture(int index);
  virtual bool SkipUploadYUV(int index) { return false; }

  bool UploadNV12Texture(int index);
  void DeleteNV12Texture(int index);
  bool CreateNV12Texture(int index);

  bool UploadPackedYUVTexture(int index);
  void DeletePackedYUVTexture(int index);
  bool CreatePackedYUVTexture(int index);

  void CalculateTextureSourceRects(int source, int num_planes);

  // renderers
  void RenderToFBO(int index, int field);
  void RenderFromFBO();
  //! Hades: what a showing of this picture by the two passes is drawn with (KODI::REPEAT): false where it is
  //! not one that is copied exactly; it is then drawn again
  bool RepeatKeyOf(int index, KODI::REPEAT::RepeatKey& key);
  void RenderSinglePass(int index, int field); // single pass glsl renderer

  // hooks for HwDec rendering
  virtual bool LoadShadersHook() { return false; }
  virtual bool RenderHook(int idx) { return false; }
#ifdef HAVE_DVBRIDGE
  // Failure is terminal for this frame: never silently use the ordinary shader.
  virtual bool RenderDVBridge(int idx);
  //! Whether this renderer can draw the picture natively now: its surface, orientation and
  //! geometry. (Hades: the base renderer, pictures in system memory, can draw one that the
  //! processor decoded of single-layer Dolby Vision, VideoPicture::doviFromCpu, from the planes that
  //! it uploads: DVCpuPicture().)
  virtual bool CanRenderDVBridge(const VideoPicture& picture) const;
  //! Where the picture goes in the 3840x2160 transport raster; false when it cannot be drawn
  //! natively (Hades: nothing of it on the raster; zoom, stretching and shifts are drawn with the
  //! part of the picture shown, DVBRIDGE::ViewGeometry()). Render thread.
  bool DVGeometry(dvbridge_geometry& geometry) const;
  //! Also publishes whether the geometry allows native output, for the player thread.
  void ManageRenderArea() override;
  //! Hades (3.0): native Dolby Vision that the display maps (not Low-Latency, which Hades maps, nor HDR over the tunnel)
  bool LeavesPictureAsItIs() const override { return m_dvRequested && !m_hdr10Tunnel && !m_dvLowLatency; }
  bool SmallerNotSmooth() const override;
  std::atomic<bool> m_dvGeometryUsable{false};
  //! Hades: why a picture that the processor decoded of single-layer Dolby Vision cannot go to the
  //! bridge from the planes of this renderer (nullptr: it can; "" it is no such picture)
  const char* DVCpuWhyNot(const VideoPicture& picture) const;
  bool DVCpuPicture(const VideoPicture& picture) const { return !DVCpuWhyNot(picture); }
  //! Hades: the three planes of the picture in buffer idx as the bridge imports them
  //! (DVBRIDGE_YUV420P10), uploaded first where they are not; false where it is no such picture
  bool DVCpuPlanes(int idx, dvbridge_gl_plane planes[3]);
  //! Hades: how the two views of a 3D picture lie in it, as the bridge takes it
  //! (CDVBridgeGLES::Layer::stereo: KODI::UTILS::STEREO3D::Packing), 0 not a 3D picture
  int StereoPacking() const;
  //! Hades: what a 3D video goes out as, and why: to the log and the player information (Configure())
  void TellStereoVideo(const VideoPicture& picture, int transfer);
  //! Hades: a picture of the processor that the bridge could not prepare (rate-limited log)
  bool DVCpuRejected(const char* stage);
  DVBRIDGE::DiagnosticFailures m_dvCpuRejected;
  //! The picture asks for native output and this renderer can draw it natively.
  bool WantsDVBridge(const VideoPicture& picture) const;
  //! Native output starts or ends with this picture: the renderer is configured again.
  bool DVBridgeConfigChanged(const VideoPicture& picture) const;
  std::atomic<bool> m_dvRequested{false};
  //! Hades: native output is HDR over the tunnel (YCbCr 4:2:2 at 12 bits in the RGB 8 bpc
  //! transport),
  //! not Dolby Vision: the pictures are drawn as they are (RenderHdr10Tunnel()), with no metadata
  std::atomic<bool> m_hdr10Tunnel{false};
  //! Hades: draw an HDR picture as it is into the tunnel: 1 drawn, -1 not
  virtual int RenderHdr10Tunnel(int idx) { return -1; }
  //! Hades: the last picture asked for native Dolby Vision output and the output takes it,
  //! whatever this renderer can draw. With a view setting that keeps the picture on the
  //! ordinary output, that is the reason the player information gives.
  mutable std::atomic<bool> m_dvAsked{false};
  /*!
   * \brief Hades: draw a Dolby Vision picture reconstructed, for output as HDR10
   * \return 1: this picture; 0: it could not be reconstructed, and the one before it is shown
   *         in its place; -1: nothing was drawn
   */
  virtual int RenderDVConversion(int idx);
  //! Whether this renderer can draw the picture that way: its surface and orientation. (Hades:
  //! the base renderer, one that the processor decoded of single-layer Dolby Vision:
  //! DVCpuPicture().)
  virtual bool CanConvertDV(const VideoPicture& picture) const;
  //! The picture is not drawn natively, is one that is reconstructed and sent as HDR10, and
  //! this renderer can draw it so.
  bool WantsDVConversion(const VideoPicture& picture) const;
  std::atomic<bool> m_dvConvert{false};
  //! Hades: ... mapped to SDR, the output taking no HDR10 (VideoPicture::doviConvertSdr)
  std::atomic<bool> m_dvConvertSdr{false};
  //! Hades: the tone mapping method of the video asks for the BT.2390 curve with libplacebo's
  //! knee (VS_TONEMAPMETHOD_BT2390_LIBPLACEBO) for a mapping to SDR; and what the renderer was
  //! configured with (a mapping to SDR is taken again when that changes)
  bool LibplaceboKneeWanted() const;
  bool m_dvLibplaceboKnee = false;
  //! Hades: a frame the bridge drew can be the previous one or have its own measured packet.
  enum class HDRDraw { CURRENT, REBUILT, SCALE_REPEAT };
  HDRDraw m_hdrDraw = HDRDraw::CURRENT;
  std::optional<KODI::WINDOWING::HDRFrame> m_scaledFrame;
  //! The conversion selected by this renderer. Zero on all other paths.
  unsigned int m_conversionVideo = 0;
  void DiscardConvertedPicture();
  //! The picture that the renderer was configured with had Dolby Vision metadata, which
  //! describes the HDR10 output
  std::atomic<bool> m_dvConvertDescribed{false};
  //! Hades: the reconstruction is mapped to the display (TakeDVConversionMapping() when the
  //! renderer was configured)
  bool m_dvConvertMapped = false;
  //! Hades: ... to SDR, and the bridge can map the base layer of the stream there as a picture
  //! that is not reconstructed (DVBRIDGE::WantsPlainMapping(): profiles 7 and 8.1, never 5)
  bool m_dvConvertBaseMapped = false;
  //! Hades: the picture in that buffer is shown from its base layer by Kodi's own way (or, mapped
  //! to SDR, by the bridge: m_dvConvertBaseMapped, RenderPlainMapping()) when nothing
  //! reconstructed can be shown for it (DVBRIDGE::ConversionShowsBase())
  bool DVConversionShowsBase(int idx) const;
  //! pictures in a row that could not be reconstructed, and the last of them (one that is drawn
  //! again, as while paused, counts once; Hades: a frame with nothing to draw into the window does
  //! not count, DVBRIDGE::ConversionGiveUpCount)
  DVBRIDGE::ConversionGiveUpCount m_dvConvertGiveUp;
  //! Hades: why the renderer itself gave the bridge nothing for the last picture, or none; and what
  //! the line of kodi.log says where the reconstruction is given up (that, else the window's:
  //! CWinSystemGbmGLESContext::DVConversionWhy())
  const char* m_dvConvertWhy = nullptr;
  std::string DVConversionFailure(bool field) const;
  //! The window system's count of late output restorations when this renderer was configured.
  unsigned int m_dvOutputRestores = 0;
  /*!
   * \brief Hades: draw a picture that is not reconstructed (HDR10, HLG) mapped to SDR by the bridge
   * \return as RenderDVConversion(): 1 this picture, 0 the one before it, -1 nothing
   */
  virtual int RenderPlainMapping(int idx);
  //! The picture is one that the bridge maps to SDR where the method of the video is that of a
  //! reference display (DVBRIDGE::WantsPlainMapping()), and this renderer can draw it so
  bool WantsPlainMapping(const VideoPicture& picture) const;
  std::atomic<bool> m_plainMap{false};
  //! Hades: ... or an HDR10 or HDR10+ picture adapted to the display by the bridge
  //! (DVBRIDGE::WantsHdr10Adapt()), drawn the same way to an HDR10 output, and this renderer can
  bool WantsHdr10Adapt(const VideoPicture& picture) const;
  bool m_plainAdapt = false; //!< m_plainMap is that
  bool m_sceneMapped = false; //!< ... mapped by its own scene (GetRenderInfo())
  //! Hades: the HDR10+ metadata of a picture (CPictureBuffer::hdr10PlusDynamic, of a picture of that
  //! transfer function) as the bridge maps it (dvbridge_hdr10plus_plain()): into plain.hdr10plus,
  //! nothing where it has none or is not PQ; and why its tone curve is not taken (curveWhy, may be
  //! nullptr)
  static void PlainHdr10Plus(const std::shared_ptr<const AVDynamicHDRPlus>& metadata,
                             AVColorTransferCharacteristic transfer,
                             dvbridge_plain& plain,
                             const char** curveWhy = nullptr);
  //! Hades: ... and those of the picture of buffer idx drawn natively, for Dolby Vision Low-Latency
  //! (CDVBridgeGLES::Layer::hdr10plus): a picture of HDR10+ sent as Dolby Vision has its own
  //! (KODI::UTILS::HDR10PLUS::ForDolbyVision()), any other none
  void DVHdr10Plus(int idx, dvbridge_plain_hdr10plus& out) const;
  //! Hades: what the output does with the tone curve of this video's HDR10+ metadata, in the log once
  //! a video (KODI::UTILS::HDR10PLUS::CurveTold()), with its first picture that carries one or the
  //! display it is for (from RenderUpdate(), when the frame of that picture is drawn)
  void TellHdr10Plus(int index);
  bool m_hdr10PlusTold = false;
  //! Hades: the pictures drawn natively go out in Dolby Vision Low-Latency, where Hades maps them
  //! (CWinSystemGbmGLESContext::NativeDVLowLatency(), when the renderer is configured): for TellHdr10Plus()
  bool m_dvLowLatency = false;
  unsigned int m_hdr10PlusUnqueued = 0; //!< frames whose HDR10+ InfoFrame was not queued (TellHdr10Plus())
  //! pictures in a row that could not be mapped, and the last of them
  DVBRIDGE::ConversionGiveUpCount m_plainGiveUp;

  // Hades: the upscalers (videoplayer.hadesupscaler*, UpscalerChoice.h, dvbridge_upscale.h). Off by
  // default: then none of this draws anything, and every picture is drawn as before.
  //! The upscaler that the settings give this picture (by its size, and whether the file is
  //! animation), and which setting gave it; KODI::UPSCALER::OFF: Kodi's own scaling
  int UpscaleMethod(const VideoPicture& picture, KODI::UPSCALER::From* from = nullptr) const;
  //! The four settings of the upscalers as they are now for a video, by its number: what its picture profile gives,
  //! else what is saved (UpscalerChoice.h)
  KODI::UPSCALER::Settings UpscaleSettings(unsigned int video) const;
  //! The frame rate that UpscaleMethod() takes: the render manager's, or the one of Configure() until it gives one
  float UpscaleFps() const;
  //! The picture is drawn as it is by the bridge, with the upscaler: nothing else of the bridge draws
  //! it (native Dolby Vision, a reconstruction, a mapping), the settings give it one, it is drawn large
  //! enough for its shaders to run (KODI::UPSCALER::ShadersRun()), it is progressive and 2D, Kodi's
  //! brightness and contrast are as they come, and this renderer can give the bridge its planes
  //! (CanUpscale()). Whether its HDR goes out as HDR (the last condition: a picture that Kodi tone maps
  //! itself keeps Kodi's way) is decided in Configure(). why: what keeps it from it where a setting
  //! asks for an upscaler (for the log); nullptr where none does.
  bool WantsUpscale(const VideoPicture& picture, const char** why = nullptr) const;
  //! A picture that the bridge maps (to SDR, or adapted to the display) is mapped with the upscaler:
  //! the settings give it one, and it is drawn large enough for its shaders to run. why: as above.
  bool WantsMappedUpscale(const VideoPicture& picture, const char** why = nullptr) const;
  //! Hades (V11): a picture of Dolby Vision that goes out natively, drawn with the upscaler of the video: one
  //! that the bridge takes for Dolby Vision (dvbridge_upscale_for_dolby_vision()), the pictures that it draws
  //! larger than they are (the window system decides that per frame, NativeUpscaler())
  bool WantsNativeUpscale(const VideoPicture& picture, const char** why = nullptr) const;
  //! ... with the upscaler that is asked for (a change of the settings while it plays: FollowNativeUpscaler())
  bool WantsNativeUpscale(const VideoPicture& picture, const char** why, int method) const;
  //! Hades (2.0): a change of the upscaler settings while a video goes out natively (Dolby Vision, or HDR over its
  //! tunnel, which takes none), handed to the window system at once (CWinSystemGbmGLESContext::TakeUpscaler()), for the next picture that it draws; render
  //! thread, before each picture of native output. Not a configuration of the renderer again: that would end the
  //! native output and begin it again (the display would leave Dolby Vision and come back). Only where the
  //! settings changed and give the video another upscaler (KODI::UPSCALER::ChangedForVideo()); nothing else that
  //! changes while it plays hands one over.
  void FollowNativeUpscaler();
  //! Whether this renderer can give the bridge the planes of the picture: a 4:2:0 picture of the
  //! processor, three planes: of 10 bits (as for Dolby Vision of the processor), or of 8 bits where
  //! they are in GL_R8 textures (m_planarR8); CRendererVAAPIGLES, a VAAPI surface of 4:2:0 (NV12, P010,
  //! P012, P016)
  virtual bool CanUpscale(const VideoPicture& picture) const;
  //! Draw the picture of buffer idx as it is, with the upscaler, by the bridge
  //! \return as RenderPlainMapping(): 1 this picture, 0 the one before it, -1 nothing
  virtual int RenderUpscaled(int idx);
  //! The colour of the picture of buffer idx as the bridge takes it for that: an SDR picture by its
  //! matrix and primaries (those that Kodi's shaders take for it), an HDR one by its transfer and its
  //! static metadata (as RenderPlainMapping()), into plain
  void UpscaleColourOf(int idx, dvbridge_plain& plain) const;
  //! The pictures of this video are drawn so (Configure())
  std::atomic<bool> m_upscaled{false};
  //! WantsUpscale(), WantsMappedUpscale() and UpscaleMethod() when the renderer was configured: a
  //! change of one of them (the settings, the place on the screen, a failure) configures it again
  std::atomic<bool> m_upscaleAsked{false};
  std::atomic<bool> m_upscaleMappedAsked{false};
  std::atomic<int> m_upscaleMethodAsked{0};
  //! The size the picture is drawn at (ManageRenderArea(), render thread), for ShadersRun(): the largest of those
  //! drawn lately (2.0, KODI::UPSCALER::CDrawnSize)
  KODI::UPSCALER::CDrawnSize m_upscaleDrawn;
  std::atomic<float> m_upscaleDestWidth{0.0f};
  std::atomic<float> m_upscaleDestHeight{0.0f};
  //! Hades: the frame rate that Configure() was given (UpscaleMethod())
  std::atomic<float> m_upscaleConfigFps{0.0f};
  //! Hades (2.0): the settings and the picture with which the upscaler of a video of native output was handed over
  //! (Configure(), FollowNativeUpscaler(); render thread)
  KODI::UPSCALER::Settings m_upscaleSettingsAsked;
  VideoPicture m_upscalePicture;
  //! pictures in a row that could not be drawn so, and the last of them
  DVBRIDGE::ConversionGiveUpCount m_upscaleGiveUp;
  // Hades: the 3D LUT of the display (windowing/gbm/DisplayLut.h, VideoShaders/Lut3dGLES.h) for the pictures that this
  // renderer draws itself into the window, as the last step of their colour in the shader that writes them there
  //! Before a picture is drawn (and before the shaders are made): the LUT that the window system gives for what it
  //! goes out as (none for HDR passed through to the display), its table on the GPU, and the shaders made again where
  //! the LUT comes or goes. A picture drawn elsewhere than into the window (a capture) takes none and says nothing.
  void Lut3dTake();
  //! Hades (2.0): before a picture is drawn into the window, whether Kodi dithers it into the 8 bits that an Intel
  //! link carries of HDR (windowing/gbm/LinkDither.h): the shaders made again where that comes or goes
  void LinkDitherTake();
  //! Hades: the planes of a picture that these shaders draw, to the video analyser while it is open
  void TapScopesInput(int index);
  //! Hades: how the textures that UploadTexture() filled hold the picture, for the video analyser (its
  //! layout, bits and shift); false: a layout it does not read. A renderer that fills them otherwise
  //! (CRendererVAAPIGLES) says its own
  virtual bool ScopesPlanes(HADES_SCOPES::InputSource& in) const;
  //! ... the table of that LUT on the GPU (false: this GPU does not take it, and why)
  bool Lut3dTable(const dvbridge_lut* lut, std::string& why);
  //! After it is drawn: whether the shader that wrote it to the window applied the LUT, to the window system
  //! (CWinSystemGbmGLESContext::LutDrawn(): kodi.log and the player information)
  void Lut3dDrawn();
  //! The LUT that the shaders are made with now; nullptr: none
  const Shaders::GLES::CLut3dGLES* Lut3dShaders() const;
  //! A shader with the LUT could not be made on this GPU, and was made without it (which: what it is, for the log): the
  //! LUT is not tried again for this video until another one is chosen
  void Lut3dShaderFailed(const char* which);
  //! Hades: the texture of Kodi's dither for the pictures of the LUT where videoscreen.dither is off (made once)
  bool LutDitherTexture();
  // Hades: what a picture is given besides being drawn as it is (PictureExtras.h): the bands of an 8-bit SDR video
  // smoothed in its planes before anything draws them, and its sharpness, put by the copy that writes it to the window.
  // With neither, every picture is drawn as before, by the same shaders into the same framebuffer
  //! Before a picture is drawn into the window (and before LinkDitherTake() and Lut3dTake()): what it has now, by the
  //! settings, its picture profile and what the graphics kept up with, and the shaders made again where that changes
  //! what they write
  void ExtrasTake(int index, bool field);
  //! How a 4:3 video fills the screen: its picture profile, else the setting. ExtrasTake() sets the view mode again
  //! where that changes while it plays
  int Stretch43() override;
  int m_stretch43{ViewModeNormal}; //!< what the view mode was last set with
  int m_scalersFrom{-1}; //!< ScalersFrom() when the scaler was last chosen; -1: not chosen yet
  //! Whether the edges of the chroma of a video are to be cleaned: its picture profile, else the setting
  bool ChromaEdgesAsked(unsigned int video) const;
  //! The planes of the picture of this buffer with its bands smoothed (m_extrasGl), once a picture, for the pictures of
  //! this Render(); false: as they are. With the picture uploaded
  bool BandsDraw(int index);
  //! ... those planes bound to the units 0 to 2 of the YUV shaders, read as the picture's own are
  void BindSmoothed(int index) const;
  //! ... for a picture that the bridge draws with the upscaler (CWinSystemGbmGLESContext::RenderUpscaled()): nothing
  //! where it has none to smooth
  std::function<void(CDVBridgeGLES::Layer&)> BandsForBridge(int index);
  //! What is drawn next goes into a framebuffer of its own, for SharpEnd() to copy it sharpened into the one that is
  //! bound; false: it is drawn straight there, as it is
  bool SharpBegin(int index);
  //! \return false where it could not be copied: the framebuffer that was bound is bound again, and the picture is to
  //! be drawn into it as it is
  bool SharpEnd();
  //! The graphics did not keep up: what was taken back, for kodi.log. \param measured how it was found
  void ExtraTaken(KODI::PICTURE_EXTRAS::Extra extra, const std::string& measured) const;
  //! The stretch of the pictures that Kodi's shaders draw now, by the view mode (1: linear)
  static double StretchNow();
  //! Draws a quad as the strip {0, 1, 3, 2} of its corners does, read along the curve of m_stretch across the picture:
  //! \param corners the four places, \param coords for each of the count textures its four coordinates
  void DrawStretched(GLint vertexLoc,
                     const GLfloat (*corners)[3],
                     const GLint* coordLocs,
                     const GLfloat (*coords)[4][2],
                     int count) const;
  std::unique_ptr<KODI::PICTURE_EXTRAS::CExtrasGLES> m_extrasGl; //!< made with the first picture that has any
  KODI::PICTURE_EXTRAS::CMeter m_extras; //!< of the pictures that this renderer draws itself
  int m_bandsIndex = -1; //!< the buffer drawn from the planes of BandsDraw() in this Render(); -1: none
  bool m_bandsOn = false; //!< asked for the picture in hand
  bool m_bandsDither = false; //!< ... and dithered by Kodi's shaders into the 8 bits of the window
  std::optional<KODI::PICTURE_EXTRAS::BandsWhy> m_bandsWhy; //!< as last written to the log
  float m_sharpness = 0.0f; //!< of the picture in hand, 0 to 1; 0: none
  bool m_sharpTarget = false; //!< Kodi's shaders draw for SharpEnd(): without a dither, which the copy puts
  bool m_sharpLink = false; //!< ... into the 8 bits of an Intel link (LinkDitherTake())
  uint64_t m_extrasPicture = 0; //!< the last one drawn with any of them (CPictureBuffer::repeatSerial)
  //! Told with the flip of a picture that has any (KodiPictureDrawn()): over the levels of the chroma
  static constexpr int EXTRAS_TAG = 1000;
  GLint m_windowRedBits = 8; //!< the bits of what SharpEnd() copies into
  bool m_extrasIn = false; //!< the picture is being drawn for the output (DrawFrame()), not for a capture
  std::string m_sharpTold; //!< as last written to the log
  double m_stretch = 1.0; //!< of the picture that Render() draws (KODI::PICTURE_EXTRAS::StretchedAt()); 1: linear
  bool m_stretchTold = false; //!< the upscaler left out for it, said in the log
  bool m_userDithering = false; //!< videoscreen.dither (m_useDithering: whether the shaders do it now)

  Shaders::GLES::CLut3dGLES m_lut3d;
  //! the LUT of the window system whose table m_lut3d holds (compared, never read: the window system keeps it), and the
  //! signature of its file
  const void* m_lut3dOf = nullptr;
  uint64_t m_lut3dSig = 0;
  //! ... and the one that this GPU did not take
  const void* m_lut3dFailedOf = nullptr;
  uint64_t m_lut3dFailedSig = 0;
  //! the shaders are made with it (and with its 1D LUT: Hades, gles_lut3d_curve.frag), or with other steps of the
  //! picture by hand, or with both: what their text depends on (CLut3dGLES::Shape()), and that of one that this GPU did
  //! not make
  bool m_lut3dShaders = false;
  uint64_t m_lut3dShape = 0;
  uint64_t m_lut3dFailedShape = 0;
  //! the signature of the chain that the shaders have (its values: a picture of others is another one, RepeatKeyOf())
  uint64_t m_lut3dSteps = 0;
  //! Hades: those shaders dither into the 8-bit window where Kodi's own dither is off (LutDitherTexture())
  bool m_lutDither = false;
  //! Hades (2.0): ... and into the 8 bits that an Intel link carries of HDR from the 10-bit window, in the scale of
  //! its pipe (LinkDitherTake())
  bool m_linkDither = false;
  //! the picture in hand is drawn into the window (Lut3dTake() asked the window system), and the LUT it gave was
  //! refused by this GPU
  bool m_lut3dTaken = false;
  bool m_lut3dRefused = false;
  //! the table put on the GPU a part in each frame (Lut3dTake()): its layout (dvbridge_lut_atlas_layout(): points a
  //! side, slices a row, texels), the next slice of blue, the frames and the time it took so far; pending: not all of it
  //! is there yet (the picture goes without it)
  int m_lut3dSize = 0;
  int m_lut3dCols = 0;
  int m_lut3dWidth = 0;
  int m_lut3dHeight = 0;
  int m_lut3dPart = 0;
  unsigned int m_lut3dFrames = 0;
  double m_lut3dMs = 0;
  bool m_lut3dPending = false;
  //! at most this much of the table a frame
  static constexpr size_t LUT_PART_BYTES = size_t{16} << 20;
#endif
  // Hades: the chroma of the 4:2:0 pictures that this renderer draws itself (ChromaStepDown.h,
  // gles_yuv2rgb_chroma.frag): where the video places its samples, with Lanczos 3, a level down
  // where the GPU does not keep up
  //! Whether the pictures of this video are 4:2:0 in a format whose chroma the YUV shaders take
  //! (NV12, NV12_RRG; the planar YV12 formats of 4:2:0 only: they also carry 4:2:2 and 4:4:4)
  bool Chroma420();
  //! The filter of the chroma of this video's progressive pictures (KODI where it is not 4:2:0)
  KODI::CHROMA::Drawn ChromaFilter();
  //! Set the size of the chroma textures (in texels) and the siting of the video on a shader, and
  //! the filter that its way of taking the chroma reads them with (those bound to units 1 and 2)
  void SetChroma(Shaders::GLES::BaseYUV2RGBGLSLShader* shader, int width, int height) const;
  //! Say in the log, once a video and at each change, how its chroma is drawn
  void TellChroma(KODI::CHROMA::Drawn drawn);
  //! The GPU time of the pictures drawn with a filter of more than one sample
  //! (GL_EXT_disjoint_timer_query): around their drawing, and what has come back, to the step-down
  void ChromaTimerMark(bool begin, unsigned int extras = 0);
  void ChromaTimerCollect();
  //! Hades: how the pictures of a video are measured for the step-down: their GPU time where the GPU has a usable
  //! timer, else the refreshes that their commits miss where the window system reads the flips, else not at all
  KODI::CHROMA::CStepDown::Measure ChromaMeasure() const;
  //! Hades: ... on a GPU without a timer, the refreshes that came back (CFlipChain), to the step-down
  void ChromaFlipsCollect();
  //! Hades: ... what the log says of the step-down of this video
  std::string ChromaStepSaid() const;
  void ReleaseChromaTimers();
  KODI::CHROMA::CStepDown m_chroma;
  int m_chromaLocation{0}; //!< VideoPicture::chroma_position of the video
  bool m_chromaEdgesFailed{false}; //!< this GPU does not take the shader that cleans its edges
  bool m_chromaTold{false}; //!< the log said how this video's chroma is drawn
  struct ChromaTimer
  {
    GLuint begin{0};
    GLuint end{0};
    bool begun{false};
    bool pending{false};
    bool invalid{false};
    unsigned int extras{0}; //!< it is of what the picture has besides (m_extras): the generation measured; 0: of the chroma
  };
  std::array<ChromaTimer, 4> m_chromaTimers{};
  unsigned int m_chromaTimerIndex{0};
  bool m_chromaTimersMade{false};
  unsigned int m_chromaTimed{0}; //!< pictures timed at this level, for the log
  //! whether the GPU lost its time since these timers last asked (CGpuDisjoint, of the window system)
  KODI::WINDOWING::GBM::CGpuDisjoint::Reader m_chromaDisjoint;
  double m_chromaSumMs{0};
  virtual void AfterRenderHook(int idx) {}

  struct
  {
    CFrameBufferObject fbo;
    float width{0.0};
    float height{0.0};
  } m_fbo;

  int m_iYUVRenderBuffer{0};
  //! Hades: the slot of the picture that Render() drew last with Kodi's own shaders, whole (not a
  //! field), and whether in two passes (its picture before the scaler is then in m_fbo); -1 where
  //! the last picture was drawn another way, or not drawn (CaptureVideoOwnSize())
  int m_ownDrawn{-1};
  bool m_ownDrawnMultiPass{false};
  //! Hades: a picture of the two passes shown again with nothing changed, copied from what its last showing
  //! drew (KODI::REPEAT, RepeatKeyOf()): when to keep it, the copy, the colour settings it was drawn with (and
  //! how many times they changed), the pictures counted, and whether the log said so for this renderer
  KODI::REPEAT::CRepeatCadence m_repeatCadence;
  KODI::REPEAT::CRepeatCopyGLES m_repeatCopy;
  CVideoSettings m_repeatSettings;
  uint64_t m_repeatSettingsChanges{0};
  uint64_t m_repeatSerials{0};
  //! (the picture that the first pass last drew into m_fbo, where it was one that can be copied; 0 for none)
  uint64_t m_repeatFboPicture{0};
  bool m_repeatTold{false};
  int m_NumYUVBuffers{0};

  bool m_bConfigured{false};
  bool m_bValidated{false};
  GLenum m_textureTarget = GL_TEXTURE_2D;
  int m_renderMethod{RENDER_GLSL};
  RenderQuality m_renderQuality{RQ_SINGLEPASS};

  // Dithering
  bool m_useDithering{false};
  unsigned int m_ditherDepth{0};
  unsigned int m_srcColorBits{8};
  bool m_srcFullRange{false};
  GLuint m_ditherTex{0};

  // Raw data used by renderer
  int m_currentField{FIELD_FULL};
  bool m_reloadShaders{false};
  CRenderSystemGLES *m_renderSystem{nullptr};
  GLenum m_pixelStoreKey{0};
  //! Hades: the planes of an 8-bit planar picture in GL_R8 textures that read as the GL_LUMINANCE and
  //! GL_ALPHA ones did (texture swizzles, OpenGL ES 3), which libplacebo can also take (CanUpscale()); false:
  //! GL_LUMINANCE and GL_ALPHA, as before
  bool m_planarR8{false};

  struct CYuvPlane
  {
    GLuint id{0};
    CRect rect{0, 0, 0, 0};

    float width{0.0};
    float height{0.0};

    unsigned texwidth{0};
    unsigned texheight{0};

    //pixels per texel
    unsigned pixpertex_x{0};
    unsigned pixpertex_y{0};
  };

  struct CPictureBuffer
  {
    CYuvPlane fields[MAX_FIELDS][YuvImage::MAX_PLANES];
    YuvImage image;

    CVideoBuffer *videoBuffer{nullptr};
    bool loaded{false};
    //! Hades: the picture, counted by this renderer (KODI::REPEAT): never 0 for one it was given
    uint64_t repeatSerial{0};

    AVColorPrimaries m_srcPrimaries;
    AVColorSpace m_srcColSpace;
    AVColorTransferCharacteristic m_srcColTransfer;

    int m_srcBits{8};
    int m_srcTextureBits{8};
    bool m_srcFullRange;

    bool hasDisplayMetadata{false};
    KODI::WINDOWING::HDRFrame hdrFrame; //!< Hades: sent when this picture is drawn
    AVMasteringDisplayMetadata displayMetadata;
    bool hasLightMetadata{false};
    AVContentLightMetadata lightMetadata;
    CDVMetadataBuffer doviMetadata;
#ifdef HAVE_DVBRIDGE
    std::shared_ptr<AVFrame> doviEnhancement;
    //! Hades: VideoPicture::doviLayerNotDecoded
    bool doviLayerNotDecoded{false};
    //! Hades: where the chroma samples of the picture are, for the Dolby Vision bridge, which
    //! reconstructs the picture from its planes (VideoPicture::chroma_position)
    AVChromaLocation doviChroma = AVCHROMA_LOC_UNSPECIFIED;
    //! Hades: VideoPicture::doviSourceEpoch and VideoPicture::doviBaseIsPicture, for a picture
    //! that cannot be reconstructed (DVConversionShowsBase(), DVBRIDGE::ConversionRepeats())
    uintptr_t doviEpoch = 0;
    bool doviBaseIsPicture{false};
    //! Hades: VideoPicture::doviBaseNever: not drawn by Kodi's own shaders (Render())
    bool doviBaseNever{false};
    //! Hades: VideoPicture::doviVideo, for the bridge (CDVBridgeGLES::Layer::video)
    unsigned int doviVideo{0};
    //! Hades: VideoPicture::doviBaseTransfer, for the bridge (CDVBridgeGLES::Layer::baseTransfer)
    int doviBaseTransfer{0};
#endif
    double doviPts = DVD_NOPTS_VALUE;
    //! Hades: tells the picture in this buffer from every other one, also from one of the same
    //! time and from those of other renderers (never 0): the same picture is drawn at every
    //! refresh, and while paused
    unsigned int doviSerial = 0;
#ifdef HAVE_DVBRIDGE
    //! Hades: the duration of a frame of the stream (VideoPicture::iDuration, in the units of
    //! doviPts); 0 when not known. A gap between presented Dolby Vision frames that is longer
    //! than 1.5 of it refreshes the scene (dvbridge_set_frame_period()).
    double doviDuration = 0.0;
    //! Hades: the picture is of HDR10 measured as Dolby Vision (VideoPicture::doviMeasured), and it
    //! was given to the measurement ahead of its presentation (CRendererVAAPIGLES::MeasureAhead())
    bool doviMeasured = false;
    bool doviMeasureQueued = false;
    //! Hades: what the picture is, of HDR10+ sent as Dolby Vision (VideoPicture::doviHdr10Plus)
    unsigned int doviHdr10Plus = 0;
    //! Hades: VideoPicture::doviFromCpu
    bool doviFromCpu = false;
    //! Hades: VideoPicture::hdr10PlusDynamic and VideoPicture::doviFromHdr10Plus
    std::shared_ptr<const AVDynamicHDRPlus> hdr10PlusDynamic;
    bool doviFromHdr10Plus = false;
    //! Hades: HDR10 mapped by its own scene (videoscreen.hadeshdr10scenes): the time of the picture
    //! (VideoPicture::pts), and whether it is measured (a PQ picture that the bridge maps, with the
    //! setting on: CWinSystemGbmGLESContext::SceneMeasurePicture()) and was given to the measurement
    //! ahead of its presentation (CRendererVAAPIGLES::MeasureAhead())
    double scenePts = DVD_NOPTS_VALUE;
    bool sceneMeasured = false;
    bool sceneMeasureQueued = false;
#endif
  };

  // YUV decoder textures
  // field index 0 is full image, 1 is odd scanlines, 2 is even scanlines
  CPictureBuffer m_buffers[NUM_BUFFERS];

  void LoadPlane(CYuvPlane& plane, int type,
                 unsigned width,  unsigned height,
                 int stride, int bpp, void* data);

  Shaders::GLES::BaseYUV2RGBGLSLShader* m_pYUVProgShader{nullptr};
  Shaders::GLES::BaseYUV2RGBGLSLShader* m_pYUVBobShader{nullptr};
  Shaders::GLES::BaseVideoFilterShader* m_pVideoFilterShader{nullptr};
  ESCALINGMETHOD m_scalingMethod{VS_SCALINGMETHOD_LINEAR};
  ESCALINGMETHOD m_scalingMethodGui{VS_SCALINGMETHOD_MAX};
  bool m_fullRange;
  //! Hades: ... that of the ordinary output (UseLimitedColor() when the renderer is made); and an SDR picture
  //! that goes out in Dolby Vision with the menus (videoscreen.hadesdvsdrvideo), drawn in full range under their
  //! GUI (Configure(), RenderUpdate(); read by ConfigChanged() on the thread of the video)
  bool m_fullRangeOrdinary = true;
  std::atomic<bool> m_sdrInMenus{false};
  //! Hades: ... or that goes out in HDR10 (videoscreen.hadessdrashdr10), drawn the same way under the GUI, which is
  //! composited over it as over an HDR video (m_hdrFboActive, with m_passthroughHDR false: no HDR of the picture's
  //! own is passed through)
  std::atomic<bool> m_sdrAsHdr10{false};
  AVColorPrimaries m_srcPrimaries;
  bool m_toneMap = false;
  ETONEMAPMETHOD m_toneMapMethod = VS_TONEMAPMETHOD_OFF;
  bool m_passthroughHDR = false;
  GLint m_intermediateFormat{GL_RGBA};
  GLint m_intermediateType{GL_UNSIGNED_BYTE};
  // TODO: GL has m_intermediateGammaCorrection -- add when ported to GLES
  unsigned char* m_planeBuffer = nullptr;
  size_t m_planeBufferSize = 0;

  CRect m_lastViewRect;
  CRect m_lastSourceRect;

  // HDR FBO compositing: when active, IsGuiLayer() returns false so
  // video renders separately from GUI via RenderUpdateVideo()
  bool m_hdrFboActive{false};

  //! Hades: an SDR video of BT.2020 primaries drawn and sent in BT.2020 as it is, with the window
  //! system compositing the GUI over it in BT.2020 (KODI::UTILS::SDRWIDE): IsGuiLayer() is false
  //! then too
  bool m_sdrWide{false};
  //! Hades: ... or an HDR picture mapped to SDR (by the bridge or by Kodi's tone mapping) sent in a wider container
  //! (videoscreen.hadessdrhdrgamut), which m_sdrContainer is (KODI::UTILS::SDRWIDE::Container)
  bool m_sdrWideMapped{false};
  //! Hades: ... or an SDR video drawn into the container that videoscreen.hadessdrgamut asks for (m_sdrContainer)
  bool m_sdrWidePlain{false};
  int m_sdrContainer{0};
  //! Hades: the primaries that the shaders draw the picture in: its own where its HDR is passed
  //! through or it goes out in BT.2020 as it is, the container where an HDR picture mapped to SDR goes out in one,
  //! or an SDR video in the one asked for, BT.709 elsewhere (LoadShaders())
  AVColorPrimaries DrawnPrimaries() const;
  //! Hades: SDR in BT.2020 for the picture of a configuration whose output is the ordinary one
  //! (Configure(); wasOn: it was on before): set up, or not with the reason in the log, or ended.
  //! Hades: or, for an HDR picture mapped to SDR (mapped: by the bridge, or by Kodi's tone mapping), the container
  //! that SdrMappedContainer() gave (mappedContainer, 0: none); false where that container could not be set up.
  //! Hades: and, for an SDR video, the container that SdrVideoContainer() gave (plainContainer, 0: none)
  bool SdrWideConfigure(const VideoPicture& picture,
                        bool ordinary,
                        bool wasOn,
                        bool mapped = false,
                        int mappedContainer = 0,
                        int plainContainer = 0);
  //! Hades: ... ended during the video, with why: drawn in BT.709 from the next frame
  void SdrWideEnd(const char* why, AVColorSpace colSpace);

private:
  void ClearBackBuffer();
  void ClearBackBufferQuad();
  void DrawBlackBars();
};
