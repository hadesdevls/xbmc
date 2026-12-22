/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Resolution.h"
#include "ScreenShape.h"
#include "rendering/RenderSystemTypes.h"
#include "threads/CriticalSection.h"
#include "utils/ColorUtils.h"
#include "utils/Geometry.h" // for CRect/CPoint
#include "utils/TransformMatrix.h" // for the members m_guiTransform etc.

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <stack>
#include <string>
#include <vector>

#define D3DPRESENTFLAG_INTERLACED   1
#define D3DPRESENTFLAG_WIDESCREEN   2
#define D3DPRESENTFLAG_PROGRESSIVE  4
#define D3DPRESENTFLAG_MODE3DSBS    8
#define D3DPRESENTFLAG_MODE3DTB    16

/* what types are important for mode setting */
#define D3DPRESENTFLAG_MODEMASK ( D3DPRESENTFLAG_INTERLACED \
                                  | D3DPRESENTFLAG_MODE3DSBS  \
                                  | D3DPRESENTFLAG_MODE3DTB   )

enum VIEW_TYPE { VIEW_TYPE_NONE = 0,
                 VIEW_TYPE_LIST,
                 VIEW_TYPE_ICON,
                 VIEW_TYPE_BIG_LIST,
                 VIEW_TYPE_BIG_ICON,
                 VIEW_TYPE_WIDE,
                 VIEW_TYPE_BIG_WIDE,
                 VIEW_TYPE_WRAP,
                 VIEW_TYPE_BIG_WRAP,
                 VIEW_TYPE_INFO,
                 VIEW_TYPE_BIG_INFO,
                 VIEW_TYPE_AUTO,
                 VIEW_TYPE_MAX };

enum AdjustRefreshRate
{
  ADJUST_REFRESHRATE_OFF = 0,
  ADJUST_REFRESHRATE_ALWAYS,
  ADJUST_REFRESHRATE_ON_STARTSTOP,
  ADJUST_REFRESHRATE_ON_START,
};

enum RENDER_ORDER
{
  RENDER_ORDER_ALL_BACK_TO_FRONT = 0,
  RENDER_ORDER_BACK_TO_FRONT,
  RENDER_ORDER_FRONT_TO_BACK,
};

class CEvent;

class CGraphicContext : public CCriticalSection
{
public:
  CGraphicContext(void);
  virtual ~CGraphicContext();

  // methods related to windowing
  float GetFPS() const;
  void SetFPS(float fps);
  float GetDisplayLatency() const;
  bool IsFullScreenRoot() const;
  void ToggleFullScreen();
  /*!
   * \brief Enter or leave full screen video, switching the video resolution if needed
   * \param abortEvent see SetVideoResolution()
   */
  void SetFullScreenVideo(bool bOnOff, CEvent* abortEvent = nullptr);
  bool IsFullScreenVideo() const;
  bool IsValidResolution(RESOLUTION res);
  /*!
   * \brief Switch the video resolution on the app thread
   * \param abortEvent off the app thread, once set drop the switch and stop waiting, unless the
   *        app thread has already started it, in which case wait for it to finish
   */
  void SetVideoResolution(RESOLUTION res, bool forceUpdate, CEvent* abortEvent = nullptr);
  void ApplyModeChange(RESOLUTION res);
  void ApplyWindowResize(int newWidth, int newHeight);
  RESOLUTION GetVideoResolution() const;
  //! \brief What is on the screen: the resolution in use or, while it has a 3D output
  //! (CWinSystemBase::GetStereoOutputMode()), that output. In a split stereoscopic mode, the
  //! part of one eye.
  const RESOLUTION_INFO GetResInfo() const;
  //! \brief What the list of resolutions says of one of them, whatever its output is now
  const RESOLUTION_INFO GetResInfo(RESOLUTION res) const;
  void SetResInfo(RESOLUTION res, const RESOLUTION_INFO& info);

  void Flip(bool rendered, bool videoLayer);

  // gfx context interface
  int GetWidth() const;
  int GetHeight() const;
  bool SetViewPort(float fx, float fy , float fwidth, float fheight, bool intersectPrevious = false);
  void RestoreViewPort();
  void SetScissors(const CRect &rect);
  void ResetScissors();
  const CRect &GetScissors() const;
  const CRect GetViewWindow() const;
  //! Hades (3.0): the same without the shape of the user's screen (ScreenShape.h): where a picture that goes out as it is
  //! has its place (native Dolby Vision)
  CRect GetWholeViewWindow() const;
  //! Hades (3.0): the shape of the user's screen, which all that is drawn fits in: GetResInfo() says it as a part of the
  //! frame. Not while Kodi's own calibration is made. Any thread; whether it changed
  bool SetScreenShape(const KODI::WINDOWING::SCREEN_SHAPE::Shape& shape);
  KODI::WINDOWING::SCREEN_SHAPE::Shape GetScreenShape() const;
  void SetViewWindow(float left, float top, float right, float bottom);
  bool IsCalibrating() const;
  void SetCalibrating(bool bOnOff);
  void ResetOverscan(RESOLUTION res, OVERSCAN &overscan);
  void ResetOverscan(RESOLUTION_INFO &resinfo);
  void ResetScreenParameters(RESOLUTION res);
  void CaptureStateBlock();
  void ApplyStateBlock();
  /*! \brief Invalidates color buffer, clears the depth buffer (if used). 
   Will result in undefined color buffer values which will have to be 
   repainted. Has to be called at the beginning of a frame.
   */
  void Clear();
  /*! \brief Clears the depth buffer (if used) and the color buffer. Guaranties
   a defined color buffer value. Has to be called at the beginning of a frame.
   \param color the specified color.
   */
  void Clear(KODI::UTILS::COLOR::Color color);
  void GetAllowedResolutions(std::vector<RESOLUTION> &res);
  /*! \brief Sets the direction of the current rendering pass.
   \param renderOrder direction of the pass
   */
  void SetRenderOrder(RENDER_ORDER renderOrder);
  /*! \brief Returns the current render order mode
   \returns RENDER_ORDER returns the mode
   */
  RENDER_ORDER GetRenderOrder() { return m_renderOrder; }
  /*! \brief Resets the z-depth. Layer 0 and 1 are reserved as presentation (video) layer.
   */
  void ResetDepth() { m_layer = 2; }
  /*! \brief Reserve layers for the caller to use
   \param addLayers number of layers needed
   \returns uint32_t returns the absolute layer height
   */
  uint32_t GetDepth(uint32_t addLayers = 2);

  /* \brief Get UI scaling information from a given resolution to the screen resolution.
   Takes account of overscan and UI zooming.
   \param res the resolution to scale from.
   \param scaleX [out] the scaling amount in the X direction.
   \param scaleY [out] the scaling amount in the Y direction.
   \param matrix [out] if non-NULL, a suitable transformation from res to screen resolution is set.
   */
  void GetGUIScaling(const RESOLUTION_INFO &res, float &scaleX, float &scaleY, TransformMatrix *matrix = NULL);
  void SetRenderingResolution(const RESOLUTION_INFO &res, bool needsScaling);  ///< Sets scaling up for rendering
  void SetScalingResolution(const RESOLUTION_INFO &res, bool needsScaling);    ///< Sets scaling up for skin loading etc.
  float GetScalingPixelRatio() const;
  void InvertFinalCoords(float &x, float &y) const;
  float ScaleFinalXCoord(float x, float y) const;
  float ScaleFinalYCoord(float x, float y) const;
  float ScaleFinalZCoord(float x, float y) const;
  void ScaleFinalCoords(float &x, float &y, float &z) const;
  bool RectIsAngled(float x1, float y1, float x2, float y2) const;
  const TransformMatrix &GetGUIMatrix() const;
  float GetGUIScaleX() const;
  float GetGUIScaleY() const;
  KODI::UTILS::COLOR::Color MergeAlpha(KODI::UTILS::COLOR::Color color) const;
  KODI::UTILS::COLOR::Color MergeColor(KODI::UTILS::COLOR::Color color) const;
  void SetOrigin(float x, float y);
  void RestoreOrigin();
  void SetCameraPosition(const CPoint &camera);
  void SetStereoView(RenderStereoView view);
  RenderStereoView GetStereoView() { return m_stereoView; }
  void SetStereoMode(RenderStereoMode mode) { m_nextStereoMode = mode; }
  RenderStereoMode GetStereoMode() { return m_stereoMode; }
  //! \brief Hades: the stereoscopic mode that is drawn from the next frame on: another than
  //! GetStereoMode() while a change of it waits for that frame
  RenderStereoMode GetNextStereoMode() const { return m_nextStereoMode; }
  //! \brief Hades: each view of a 3D output goes to the place of the other eye, until told otherwise or
  //! Kodi ends (KODI::GUILIB::STEREO_OUTPUT::PlaceOf()); set between frames, on the thread that draws
  void SetEyesSwapped(bool swapped) { m_eyesSwapped = swapped; }
  bool EyesSwapped() const { return m_eyesSwapped; }
  void RestoreCameraPosition();
  void SetStereoFactor(float factor);
  void RestoreStereoFactor();

  /*!
   * \brief Hades: the depth of the interface drawn over a 3D video in full screen: a shift of each
   *        eye's picture of it, in pixels of the screen, added to the depth the skin gives each
   *        control. Set once a frame by the render manager (KODI::STEREODEPTH::CStereoDepthMeter),
   *        0 where nothing is measured.
   */
  void SetGuiDepthOverVideo(float pixels) { m_guiDepthOverVideo = pixels; }
  /*!
   * \brief Hades: whether what is drawn from now on is over the video (the controls of the
   *        full-screen video window, after the video and its subtitles, and the dialogs over it):
   *        it then takes SetGuiDepthOverVideo(). Off at each SetStereoView(), and while the video
   *        and its subtitles are drawn (CGUIWindowFullScreen::Render()).
   */
  void ApplyGuiDepthOverVideo(bool apply);
  //! Hades: whether the interface was drawn over the video in the last frame, for its depth to be
  //! chosen as it opens and kept while it is open
  void NoteGuiOverVideo(bool shown) { m_guiOverVideo = shown; }
  bool GuiOverVideo() const { return m_guiOverVideo; }
  /*! \brief Gets the depth information of the current transform matrix
   \param depthOffset adds an offset to the current depth
   \returns float normalized -1 to 1
   */
  float GetTransformDepth(int32_t depthOffset = 0);
  /*! \brief Gets the (normalized) depth information 
   \param depth to be normalized
   \returns float normalized -1 to 1
   */
  float GetNormalizedDepth(uint32_t depth);
  /*! \brief Set a region in which to clip all rendering
   Anything that is rendered after setting a clip region will be clipped so that no part renders
   outside of the clip region.  Successive calls to SetClipRegion intersect the clip region, which
   means the clip region may eventually become an empty set.  In this case SetClipRegion returns false
   to indicate that no rendering need be performed.

   This call must be matched with a RestoreClipRegion call unless SetClipRegion returns false.

   Usage should be of the form:

     if (SetClipRegion(x, y, w, h))
     {
       ...
       perform rendering
       ...
       RestoreClipRegion();
     }

   \param x the left-most coordinate of the clip region
   \param y the top-most coordinate of the clip region
   \param w the width of the clip region
   \param h the height of the clip region
   \returns true if the region is set and the result is non-empty. Returns false if the resulting region is empty.
   \sa RestoreClipRegion
   */
  bool SetClipRegion(float x, float y, float w, float h);
  void RestoreClipRegion();
  void ClipRect(CRect &vertex, CRect &texture, CRect *diffuse = NULL);
  CRect GetClipRegion();
  void AddGUITransform();
  TransformMatrix AddTransform(const TransformMatrix &matrix);
  void SetTransform(const TransformMatrix &matrix);
  void SetTransform(const TransformMatrix &matrix, float scaleX, float scaleY);
  void RemoveTransform();

  /* modifies final coordinates according to stereo mode if needed */
  CRect StereoCorrection(const CRect &rect) const;
  CPoint StereoCorrection(const CPoint &point) const;

  CRect GenerateAABB(const CRect &rect) const;

  //@todo move those somewhere else
  const std::string& GetMediaDir() const;
  void SetMediaDir(const std::string& strMediaDir);

  void SetTransferPQ(bool PQ) { m_isTransferPQ = PQ; }
  bool IsTransferPQ() const { return m_isTransferPQ; }

protected:

  void UpdateCameraPosition(const CPoint &camera, const float &factor);
  //! \param stereoChange (Hades) set again for a change of the way the eyes are drawn (Flip()):
  //!        where that leaves the output as it is, the window system keeps its mode
  //!        (CWinSystemBase::SetStereoModeInPlace())
  void SetVideoResolutionInternal(RESOLUTION res, bool forceUpdate, bool stereoChange = false);
  void ApplyVideoResolution(RESOLUTION res);
  void UpdateInternalStateWithResolution(RESOLUTION res);
  //! Hades: what follows the switch of the window system to a resolution, or its keeping the output
  //! as it is for one (CWinSystemBase::SetResolutionInPlace()): everyone who relies on the sizes
  void ResolutionSwitched(const RESOLUTION_INFO& info);
  //! \param output what is on the screen (GetResInfo()) rather than what the list says
  //! \param shaped with the shape of the user's screen in it
  const RESOLUTION_INFO ResInfo(RESOLUTION res, bool output, bool shaped = true) const;

  //! Hades: the 3D output of a resolution (CWinSystemBase::GetStereoOutputMode())
  struct StereoOutput
  {
    RESOLUTION res{RES_INVALID}; //!< RES_INVALID: there is none
    RenderStereoMode mode{RenderStereoMode::OFF}; //!< the way of drawing it is the output of
    RESOLUTION_INFO info;
    //! It is another frame than the one of the resolution (frame packed, or of another size):
    //! what is calibrated in it is not stored for the resolution
    bool foreign{false};
  };
  //! Asks the window system for the 3D output of a resolution that is being set, and keeps it
  //! \return what was kept before, when there was or is one: for a change that fails
  std::optional<StereoOutput> UpdateStereoOutput(RESOLUTION res);
  void RestoreStereoOutput(const StereoOutput& output);
  //! \param[in,out] info replaced by the 3D output of the resolution, when it has one
  bool GetStereoOutputInfo(RESOLUTION res, RESOLUTION_INFO& info) const;
  bool HasForeignStereoOutput(RESOLUTION res) const;

  int m_iScreenHeight = 576;
  int m_iScreenWidth = 720;
  std::string m_strMediaDir;
  CRect m_videoRect;
  bool m_bFullScreenRoot = true;
  bool m_bFullScreenVideo = false;
  bool m_bCalibrating = false;
  std::atomic<uint64_t> m_screenShape{0}; //!< Hades: KODI::WINDOWING::SCREEN_SHAPE::Pack()
  RESOLUTION m_Resolution = RES_INVALID;
  float m_fFPSOverride = 0.0f;

  RESOLUTION_INFO m_windowResolution;
  std::stack<CPoint> m_cameras;
  std::stack<CPoint> m_origins;
  std::stack<CRect> m_clipRegions;
  std::stack<float> m_stereoFactors;
  std::stack<CRect> m_viewStack;
  CRect m_scissors;

  class UITransform
  {
  public:
    UITransform() : matrix() {}
    UITransform(const TransformMatrix& m, const float sX = 1.0f, const float sY = 1.0f)
      : matrix(m), scaleX(sX), scaleY(sY)
    {
    }
    void Reset()
    {
      matrix.Reset();
      scaleX = scaleY = 1.0f;
    }

    TransformMatrix matrix;
    float scaleX = 1.0f;
    float scaleY = 1.0f;
  };

  UITransform m_guiTransform;
  UITransform m_finalTransform;
  std::stack<UITransform, std::vector<UITransform>> m_transforms;
  RenderStereoView m_stereoView = RenderStereoView::OFF;
  RenderStereoMode m_stereoMode = RenderStereoMode::OFF;
  RenderStereoMode m_nextStereoMode = RenderStereoMode::OFF;
  std::atomic<bool> m_eyesSwapped{false}; //!< Hades: SetEyesSwapped() (the skin reads it from others)
  //! Hades: SetGuiDepthOverVideo(), ApplyGuiDepthOverVideo() and NoteGuiOverVideo(), all on the
  //! render thread (the last one is read by the player too)
  float m_guiDepthOverVideo{0.0f};
  bool m_guiDepthApplied{false};
  std::atomic<bool> m_guiOverVideo{false};
  //! Written by the thread that sets resolutions; read by any, m_stereoOutput under its lock
  std::atomic<bool> m_stereoOutputSet{false};
  mutable std::mutex m_stereoOutputLock;
  StereoOutput m_stereoOutput;

  bool m_isTransferPQ{false};
  RENDER_ORDER m_renderOrder{RENDER_ORDER_ALL_BACK_TO_FRONT};
  uint32_t m_layer{2};
};
