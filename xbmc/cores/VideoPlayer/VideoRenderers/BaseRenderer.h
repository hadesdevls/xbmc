/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "ActiveAreaZoom.h"
#include "DebugInfo.h"
#include "RenderInfo.h"
#include "SubtitleBars.h"
#include "VideoShaders/ShaderFormats.h"
#include "cores/IPlayer.h"
#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/ContainerCrop.h"
#include "utils/Geometry.h"
#include "windowing/ScreenShape.h"

#include <string>
#include <utility>
#include <vector>

#define MAX_FIELDS 3
#define NUM_BUFFERS 6

class CSetting;
struct IntegerSettingOption;

enum EFIELDSYNC
{
  FS_NONE,
  FS_TOP,
  FS_BOT
};

// Render Methods
enum RenderMethods
{
  RENDER_METHOD_AUTO     = 0,
  RENDER_METHOD_GLSL,
  RENDER_METHOD_SOFTWARE,
  RENDER_METHOD_D3D_PS,
  RENDER_METHOD_DXVA,
  RENDER_OVERLAYS        = 99   // to retain compatibility
};

struct VideoPicture;

namespace KODI::RENDERING::CAPTURE
{
struct CaptureSpec;
struct CaptureResult;
} // namespace KODI::RENDERING::CAPTURE

class CBaseRenderer
{
public:
  CBaseRenderer();
  virtual ~CBaseRenderer();

  // Player functions
  virtual bool Configure(const VideoPicture &picture, float fps, unsigned int orientation) = 0;
  virtual bool IsConfigured() = 0;
  virtual void AddVideoPicture(const VideoPicture &picture, int index) = 0;
  virtual bool IsPictureHW(const VideoPicture& picture) { return false; }
  virtual void UnInit() = 0;
  //! Called before the renderer is deleted to be replaced by a new one for the same playback.
  virtual void PrepareForReconfigure() {}
  virtual bool Flush(bool saveBuffers) { return false; }
  virtual void SetBufferSize(int numBuffers) { }
  virtual void ReleaseBuffer(int idx) { }
  virtual bool NeedBuffer(int idx) { return false; }
#ifdef HAVE_DVBRIDGE
  //! Hades: a picture queued for presentation, before it is presented (render thread): HDR10 measured
  //! as Dolby Vision measures it ahead (CRendererVAAPIGLES)
  virtual void MeasureAhead(int idx) {}
#endif
  virtual bool IsGuiLayer() { return true; }
  //! Hades: the video is drawn after the GUI pass because the window system composites the GUI
  //! over it in the window's buffer (HDR passed through, SDR in a wide container), not because it
  //! goes to a plane or an output of its own. A frame whose GUI is not composited draws it in the
  //! GUI pass instead (KODI::RENDERING::VideoInGuiPass())
  virtual bool UnderGuiComposite() { return false; }
  //! True when video never reaches the framebuffer: a DRM plane, an Android
  //! SurfaceView, the Amlogic video layer. Such a renderer must produce its
  //! own capture frame; every other renderer is served by reading the framebuffer.
  virtual bool VideoBypassesFramebuffer() { return !IsGuiLayer(); }
  //! \brief Render this renderer's video frame for screencap into result.
  //! Overridden by renderers whose VideoBypassesFramebuffer() is true.
  //! Default: capture unavailable.
  virtual bool CaptureVideoFrame(const KODI::RENDERING::CAPTURE::CaptureSpec& spec,
                                 KODI::RENDERING::CAPTURE::CaptureResult& result)
  {
    return false;
  }
  //! Composite externally rendered video into a finished framebuffer capture.
  virtual bool CompositeVideoCapture(KODI::RENDERING::CAPTURE::CaptureResult& result)
  {
    return true;
  }
  //! Hades: the frame of the video at its own size (VideoFrameCapture.h): whether this renderer drew
  //! the picture presented last in a way of its own that gives it at its own size
  //! (CaptureVideoOwnSize()). On the thread that draws, right after the picture is presented.
  virtual bool CanCaptureVideoOwnSize() const { return false; }
  //! Hades: ... that picture at its own size (the part of it that is shown, m_sourceRect, one pixel
  //! to one), as this renderer draws it for the display but for the display's 3D LUT, into result
  //! (pixels, size, format; not the colour tags); how, a few words for kodi.log
  virtual bool CaptureVideoOwnSize(KODI::RENDERING::CAPTURE::CaptureResult& result,
                                   std::string& how)
  {
    return false;
  }
  // Render info, can be called before configure
  virtual CRenderInfo GetRenderInfo() { return CRenderInfo(); }
  virtual void Update() = 0;
  virtual void RenderUpdate(
      int index, int index2, bool clear, unsigned int flags, unsigned int alpha) = 0;
  virtual bool ConfigChanged(const VideoPicture &picture) = 0;
  //! The display is told the HDR static metadata of each picture as it is drawn (Hades:
  //! CWinSystemBase::SetHDRFrame()): a picture that differs only in them is not another
  //! configuration.
  virtual bool SupportsLiveHDRMetadata() const { return false; }

  // Feature support
  virtual bool SupportsMultiPassRendering() = 0;
  virtual bool Supports(ERENDERFEATURE feature) const { return false; }
  virtual bool Supports(ESCALINGMETHOD method) const = 0;

  virtual bool WantsDoublePass() { return false; }

  void SetFps(float fps) { m_fps = fps; }
  void SetViewMode(int viewMode);

  /*! \brief Get video rectangle and view window
  \param source is original size of the video
  \param dest is the target rendering area honoring aspect ratio of source
  \param view is the entire target rendering area for the video (including black bars)
  */
  void GetVideoRect(CRect& source, CRect& dest, CRect& view) const;
  /*!
   * \brief Hades: the depth of the whole 3D picture (StereoPictureDepth.h): the picture of each eye is
   *        drawn moved to a side. GetVideoRect() goes on giving the place without it, the same for both
   *        eyes, which is what the subtitles are laid out in (they are moved apart from it).
   * \param depth a share of the width of the picture, more is nearer; 0 for a 2D video
   */
  void SetPictureDepth(float depth);
  float GetAspectRatio() const;
  unsigned int GetOrientation() const { return m_renderOrientation; }

  static void SettingOptionsRenderMethodsFiller(const std::shared_ptr<const CSetting>& setting,
                                                std::vector<IntegerSettingOption>& list,
                                                int& current);

  void SetVideoSettings(const CVideoSettings &settings);

  /*!
   * \brief Hades: what the picture about to be presented is zoomed to (ActiveAreaZoom.h), before
   *        it is presented (render thread); menu: a disc menu is shown over it
   */
  void SetActiveAreaZoom(const ACTIVEAREA::Decision& zoom, bool menu)
  {
    m_activeArea = zoom;
    m_activeAreaMenu = menu;
  }
  /*!
   * \brief Hades: the part of the picture that the file says is shown (ContainerCrop.h,
   *        VideoPicture::crop), before Configure(): drawn as the source rectangle, in 2D
   *        (ManageRenderArea())
   */
  void SetContainerCrop(const KODI::CONTAINER_CROP::Crop& crop) { m_crop = crop; }
  //! Hades: the crop that the last place computed draws (none in 3D)
  KODI::CONTAINER_CROP::Crop ContainerCropShown() const { return m_cropShown; }
  //! Hades: the last place computed (ManageRenderArea()) is the zoom to the active area
  bool ActiveAreaZoomed() const { return m_activeAreaOn; }
  /*!
   * \brief Hades (3.0): the pictures go out as they are, and nothing but a setting of the user's view moves them: native
   *        Dolby Vision that the display maps. The shape of the user's screen (windowing/ScreenShape.h) is then for what is
   *        drawn over them, and for a film that goes in with nothing of it lost (IntoShape())
   */
  virtual bool LeavesPictureAsItIs() const { return false; }
  //! ... and one that goes in made smaller, as the user asked, did not play smoothly in this video
  virtual bool SmallerNotSmooth() const { return false; }

  //! Hades: subtitles in the black bars (SubtitleBars.h): the setting is on (looked at by the
  //! renderer that measures the bars), and the bar under the picture that the subtitles may go into
  //! (render thread)
  bool SubtitleBarsOn() const { return m_subtitleBarsOn; }
  //! Hades: ... and they go inside the picture, just above the bar (subtitles.hadesinpicture), not into it
  bool SubtitlesInPicture() const { return m_subtitlesInPicture; }
  //! Hades: ... and the bars are measured: for subtitles in the black bars, or for the lens memory
  //! of a projector (network/ProjectorFeed.h), or while the video analyzer is open
  bool BarsMeasured() const { return m_barsMeasured; }
  //! True while the first active picture bounds are being checked for clipping.
  virtual bool CheckingBars(float, float) const { return false; }
  //! Hades (3.0): the peak of the display that the film was mastered on, as the picture that is drawn says it (cd/m2;
  //! 0: it does not)
  virtual double MasteringPeak() const { return 0.0; }
  const KODI::SUBTITLES::BARS::Bar& SubtitleBars() const { return m_subtitleBars.Now(); }
  //! Hades: ... and the bar above the picture (its rows at the top), for subtitles inside the picture
  const KODI::SUBTITLES::BARS::Bar& SubtitleBarsTop() const { return m_subtitleBarsTop.Now(); }
  //! Hades: ... the active area of the Dolby Vision picture about to be presented (level 5) leaves
  //! bottom rows of its height rows under it (0: none, or no area of its own: SetPictureL5Bars(0, 0))
  void SetPictureL5Bars(int height, int bottom, int top = 0, bool bitmapArea = false)
  {
    // This frame can be the first with a request. Initialize before taking
    // its metadata, so opening the measurement later cannot discard it.
    if (bitmapArea != m_bitmapAreaWanted && !m_barsMeasured)
    {
      m_subtitleBars.Reset();
      m_subtitleBarsTop.Reset();
    }
    m_bitmapAreaWanted = bitmapArea;
    if ((m_barsMeasured || bitmapArea) && height > 0)
    {
      m_subtitleBars.L5(height, bottom);
      // (Hades: and the top rows above it, for subtitles inside the picture)
      m_subtitleBarsTop.L5(height, top);
    }
  }

  /*!
   * \brief Hades: the gamut of the SDR picture this renderer sends (render thread), for the picture
   *        mode of a projector (network/ProjectorFeed.h): 0 BT.709 (or HDR, or none of its own), 1
   *        BT.2020 (an SDR video of BT.2020, or HDR mapped to SDR in it), 2 DCI-P3 with the white of
   *        D65 (HDR mapped to SDR in it); KODI::UTILS::SDRWIDE::Container
   */
  virtual int SdrGamutOut() const { return 0; }

  // Gets debug info from render buffer
  virtual DEBUG_INFO_VIDEO GetDebugInfo(int idx) { return {}; }

protected:
  //! Hades (3.0): where the film of native Dolby Vision is with a shape of the user's screen set (LeavesPictureAsItIs())
  KODI::WINDOWING::SCREEN_SHAPE::NativeFit NativeFit() const { return m_nativeFit; }
  //! Hades: how a 4:3 video fills the screen (videoplayer.stretch43), for SetViewMode()
  virtual int Stretch43();
  void CalcDestRect(float offsetX,
                    float offsetY,
                    float width,
                    float height,
                    float inputFrameRatio,
                    float zoomAmount,
                    float verticalShift,
                    CRect& destRect);
  void CalcNormalRenderRect(float offsetX, float offsetY, float width, float height,
                            float inputFrameRatio, float zoomAmount, float verticalShift);
  //! the destination cut to the view where Kodi cuts it (and the source with it), then the points
  //! drawn; the second half of CalcNormalRenderRect()
  void ClipRenderRect(float offsetX, float offsetY, float width, float height);
  //! ... the cut itself
  void CutTo(const CRect& view);
  //! Hades: SetPictureDepth(), for the eye drawn now: after the place of the picture is known
  void MoveInDepth();
  //! Hades: the place of the zoom to the active area (ActiveAreaZoom.h), where it is asked and
  //! drawn: true with m_destRect set; false where Kodi's own place is to be computed. Logs its
  //! changes.
  bool ZoomToActiveArea(unsigned int stereoMode, float inputFrameRatio);
  //! Hades (3.0): the film in a picture of width x height, for the shape of the user's screen (ActiveAreaZoom.h: ForShape())
  ACTIVEAREA::Decision FilmForShape(unsigned int stereoMode, int width, int height) const;
  //! Hades (3.0): native Dolby Vision in that shape: into m_nativeFit where its film is and why, and into m_nativeDest where
  //! the whole picture falls where it is moved. Logs its changes. \return the film goes in as every other film
  bool IntoShape(float inputFrameRatio);
  void CalculateFrameAspectRatio(unsigned int desired_width, unsigned int desired_height);
  virtual void ManageRenderArea();
  virtual void ReorderDrawPoints();
  virtual EShaderFormat GetShaderFormat();
  void MarkDirty();
  void EnableAlwaysClip();

  //@todo drop those
  void saveRotatedCoords();//saves the current state of m_rotatedDestCoords
  void syncDestRectToRotatedPoints();//sync any changes of m_destRect to m_rotatedDestCoords
  void restoreRotatedCoords();//restore the current state of m_rotatedDestCoords from saveRotatedCoords

  unsigned int m_sourceWidth = 720;
  unsigned int m_sourceHeight = 480;
  float m_sourceFrameRatio = 1.0f;
  float m_fps = 0.0f;

  unsigned int m_renderOrientation = 0; // orientation of the video in degrees counter clockwise
  // for drawing the texture with glVertex4f (holds all 4 corner points of the destination rect
  // with correct orientation based on m_renderOrientation
  // 0 - top left, 1 - top right, 2 - bottom right, 3 - bottom left
  CPoint m_rotatedDestCoords[4];
  CPoint m_savedRotatedDestCoords[4];//saved points from saveRotatedCoords call

  CRect m_destRect;
  CRect m_sourceRect;
  CRect m_viewRect;
  //! Hades: SetContainerCrop(), and ContainerCropShown()
  KODI::CONTAINER_CROP::Crop m_crop;
  KODI::CONTAINER_CROP::Crop m_cropShown;

  // rendering flags
  unsigned m_iFlags = 0;
  AVPixelFormat m_format = AV_PIX_FMT_NONE;

  CVideoSettings m_videoSettings;

  //! Hades: subtitles in the black bars (SubtitleBars.h): the setting, and the bar of the video
  bool m_subtitleBarsOn = false;
  //! Hades: SubtitlesInPicture()
  bool m_subtitlesInPicture = false;
  //! Hades: the bars are measured (BarsMeasured())
  bool m_barsMeasured = false;
  bool m_bitmapAreaWanted = false; //!< Requested separately from black-bar placement
  KODI::SUBTITLES::BARS::CBarsHysteresis m_subtitleBars;
  KODI::SUBTITLES::BARS::CBarsHysteresis m_subtitleBarsTop; //!< Hades: the bar above the picture

private:
  bool m_alwaysClip = false;
  //! Hades: SetPictureDepth(), and the place of the picture where it is moved (GetVideoRect())
  float m_pictureDepth = 0.0f;
  bool m_movedInDepth = false;
  CRect m_placeSource;
  CRect m_placeDest;
  //! Hades: the zoom to the active area (SetActiveAreaZoom()), whether the last place is it, and
  //! what the log said last (a line only when it changes)
  ACTIVEAREA::Decision m_activeArea;
  bool m_activeAreaMenu = false;
  bool m_activeAreaOn = false;
  bool m_shaped = false; //!< (3.0) the film goes into the shape of the user's screen (windowing/ScreenShape.h)
  //! Hades (3.0): IntoShape()
  KODI::WINDOWING::SCREEN_SHAPE::NativeFit m_nativeFit = KODI::WINDOWING::SCREEN_SHAPE::NativeFit::NONE;
  CRect m_nativeDest;
  struct
  {
    bool said = false;
    bool on = false;
    ACTIVEAREA::Area area;
    CRect dest;
    const char* off = nullptr;
  } m_activeAreaLogged;
};
