/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "BaseRenderer.h"

#include "ServiceBroker.h"
#include "StereoPictureDepth.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFlags.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/SettingDefinitions.h"
#include "utils/MathUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <cstdlib> // std::abs(int) prototype


CBaseRenderer::CBaseRenderer()
{
  for (int i=0; i < 4; i++)
  {
    m_rotatedDestCoords[i].x = 0;
    m_rotatedDestCoords[i].y = 0;
    m_savedRotatedDestCoords[i].x = 0;
    m_savedRotatedDestCoords[i].y = 0;
  }
}

CBaseRenderer::~CBaseRenderer()
{
  // Hades: what this renderer told the player information of the zoom to the active area ends with
  // it (ZoomToActiveArea())
  if (m_activeAreaLogged.said)
    ACTIVEAREA::SetShown({});
}

float CBaseRenderer::GetAspectRatio() const
{
  return m_sourceFrameRatio;
}

void CBaseRenderer::GetVideoRect(CRect& source, CRect& dest, CRect& view) const
{
  source = m_movedInDepth ? m_placeSource : m_sourceRect;
  dest = m_movedInDepth ? m_placeDest : m_destRect;
  view = m_viewRect;
}

void CBaseRenderer::SetPictureDepth(float depth)
{
  if (depth == m_pictureDepth)
    return;
  m_pictureDepth = depth;
  // (the strips at the sides too: the whole window)
  if (CGUIComponent* gui = CServiceBroker::GetGUI())
    gui->GetWindowManager().MarkDirty();
}

void CBaseRenderer::MoveInDepth()
{
  m_movedInDepth = false;
  if (m_pictureDepth == 0.0f || m_renderOrientation != 0)
    return;
  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  m_placeSource = m_sourceRect;
  m_placeDest = m_destRect;
  if (!KODI::STEREODEPTH::MoveEye(gfx.GetStereoMode(), gfx.GetStereoView(), m_pictureDepth,
                                  m_sourceRect.x1, m_sourceRect.x2, m_destRect.x1, m_destRect.x2))
    return;
  m_movedInDepth = true;
  ReorderDrawPoints();
}

inline void CBaseRenderer::ReorderDrawPoints()
{
  // 0 - top left, 1 - top right, 2 - bottom right, 3 - bottom left
  float origMat[4][2] = {{m_destRect.x1, m_destRect.y1},
                         {m_destRect.x2, m_destRect.y1},
                         {m_destRect.x2, m_destRect.y2},
                         {m_destRect.x1, m_destRect.y2}};

  int pointOffset = m_renderOrientation / 90;

  // if renderer doesn't support rotation
  // treat orientation as 0 degree so that
  // ffmpeg might handle it.
  if (!Supports(RENDERFEATURE_ROTATION))
  {
    pointOffset = 0;
  }

  for (int destIdx=0, srcIdx=pointOffset; destIdx < 4; destIdx++)
  {
    m_rotatedDestCoords[destIdx].x = origMat[srcIdx][0];
    m_rotatedDestCoords[destIdx].y = origMat[srcIdx][1];

    srcIdx++;
    srcIdx = srcIdx % 4;
  }
}

void CBaseRenderer::saveRotatedCoords()
{
  for (int i = 0; i < 4; i++)
    m_savedRotatedDestCoords[i] = m_rotatedDestCoords[i];
}

void CBaseRenderer::syncDestRectToRotatedPoints()
{
  m_rotatedDestCoords[0].x = m_destRect.x1;
  m_rotatedDestCoords[0].y = m_destRect.y1;
  m_rotatedDestCoords[1].x = m_destRect.x2;
  m_rotatedDestCoords[1].y = m_destRect.y1;
  m_rotatedDestCoords[2].x = m_destRect.x2;
  m_rotatedDestCoords[2].y = m_destRect.y2;
  m_rotatedDestCoords[3].x = m_destRect.x1;
  m_rotatedDestCoords[3].y = m_destRect.y2;
}

void CBaseRenderer::restoreRotatedCoords()
{
  for (int i = 0; i < 4; i++)
    m_rotatedDestCoords[i] = m_savedRotatedDestCoords[i];
}

void CBaseRenderer::CalcDestRect(float offsetX,
                                 float offsetY,
                                 float width,
                                 float height,
                                 float inputFrameRatio,
                                 float zoomAmount,
                                 float verticalShift,
                                 CRect& destRect)
{
  // if view window is empty, set empty destination
  if (height == 0 || width == 0)
  {
    destRect.SetRect(0.0f, 0.0f, 0.0f, 0.0f);
    return;
  }

  // scale up image as much as possible
  // and keep the aspect ratio (introduces with black bars)
  // calculate the correct output frame ratio (using the users pixel ratio setting
  // and the output pixel ratio setting)

  float outputFrameRatio = inputFrameRatio / CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo().fPixelRatio;

  // allow a certain error to maximize size of render area
  float fCorrection = width / height / outputFrameRatio - 1.0f;
  float fAllowed = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_VIDEOPLAYER_ERRORINASPECT) * 0.01f;
  if (fCorrection > fAllowed)
    fCorrection = fAllowed;
  if (fCorrection < -fAllowed)
    fCorrection = - fAllowed;

  outputFrameRatio *= 1.0f + fCorrection;

  bool isRotated = false;
  if (m_renderOrientation == 90 ||
      m_renderOrientation == 270)
    isRotated = true;

  float newWidth;
  float newHeight;

  if (!isRotated)
  {
    // maximize the movie width
    newWidth = width;
    newHeight = newWidth / outputFrameRatio;
    if (newHeight > height)
    {
      newHeight = height;
      newWidth = newHeight * outputFrameRatio;
    }
  }
  else
  {
    // maximize the movie height
    newHeight = std::min(width, height);
    newWidth = newHeight / outputFrameRatio;
    if (newWidth > width)
    {
      newWidth = std::min(width, height);
      newHeight = newWidth * outputFrameRatio;
    }
  }

  // Scale the movie up by set zoom amount
  newWidth *= zoomAmount;
  newHeight *= zoomAmount;

  // if we are less than one pixel off use the complete screen instead
  if (std::abs(newWidth - width) < 1.0f)
    newWidth = width;
  if (std::abs(newHeight - height) < 1.0f)
    newHeight = height;

  // Centre the movie
  float posY = (height - newHeight) / 2;
  float posX = (width - newWidth) / 2;

  // vertical shift range -1 to 1 shifts within the top and bottom black bars
  // if there are no top and bottom black bars, this range does nothing
  float blackBarSize = std::max((height - newHeight) / 2.0f, 0.0f);
  posY += blackBarSize * std::max(std::min(verticalShift, 1.0f), -1.0f);

  // vertical shift ranges -2 to -1 and 1 to 2 will shift the image out of the screen
  // if vertical shift is -2 it will be completely shifted out the top,
  // if it's 2 it will be completely shifted out the bottom
  float shiftRange = std::min(newHeight, newHeight - (newHeight - height) / 2.0f);
  if (verticalShift > 1.0f)
    posY += shiftRange * (verticalShift - 1.0f);
  else if (verticalShift < -1.0f)
    posY += shiftRange * (verticalShift + 1.0f);

  destRect.x1 = static_cast<float>(MathUtils::round_int(static_cast<double>(posX + offsetX)));
  destRect.x2 = destRect.x1 + MathUtils::round_int(static_cast<double>(newWidth));
  destRect.y1 = static_cast<float>(MathUtils::round_int(static_cast<double>(posY + offsetY)));
  destRect.y2 = destRect.y1 + MathUtils::round_int(static_cast<double>(newHeight));
}

void CBaseRenderer::CalcNormalRenderRect(float offsetX,
                                         float offsetY,
                                         float width,
                                         float height,
                                         float inputFrameRatio,
                                         float zoomAmount,
                                         float verticalShift)
{
  CalcDestRect(offsetX, offsetY, width, height, inputFrameRatio, zoomAmount, verticalShift,
               m_destRect);

  // bail out if view window is empty
  if (height == 0 || width == 0)
    return;

  ClipRenderRect(offsetX, offsetY, width, height);
}

void CBaseRenderer::ClipRenderRect(float offsetX, float offsetY, float width, float height)
{
  // clip as needed
  if (m_alwaysClip || !(CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenVideo() ||
                        CServiceBroker::GetWinSystem()->GetGfxContext().IsCalibrating()))
  {
    CutTo(CRect(offsetX, offsetY, offsetX + width, offsetY + height));
  }

  ReorderDrawPoints();
}

void CBaseRenderer::CutTo(const CRect& view)
{
  const CRect original(m_destRect);
  m_destRect.Intersect(view);
  if (m_destRect != original)
  {
    float scaleX = m_sourceRect.Width() / original.Width();
    float scaleY = m_sourceRect.Height() / original.Height();
    m_sourceRect.x1 += (m_destRect.x1 - original.x1) * scaleX;
    m_sourceRect.y1 += (m_destRect.y1 - original.y1) * scaleY;
    m_sourceRect.x2 += (m_destRect.x2 - original.x2) * scaleX;
    m_sourceRect.y2 += (m_destRect.y2 - original.y2) * scaleY;
  }
}

//***************************************************************************************
// CalculateFrameAspectRatio()
//
// Considers the source frame size and output frame size (as suggested by mplayer)
// to determine if the pixels in the source are not square.  It calculates the aspect
// ratio of the output frame.  We consider the cases of VCD, SVCD and DVD separately,
// as these are intended to be viewed on a non-square pixel TV set, so the pixels are
// defined to be the same ratio as the intended display pixels.
// These formats are determined by frame size.
//***************************************************************************************
void CBaseRenderer::CalculateFrameAspectRatio(unsigned int desired_width, unsigned int desired_height)
{
  m_sourceFrameRatio = (float)desired_width / desired_height;

  // Hades: the display size of the part of the picture that the file says is shown
  // (ContainerCrop.h) is the file's own: none of the corrections below for the sizes of DVD and
  // VCD pictures, made for the whole picture
  if (m_crop.Any())
    return;

  // Check whether mplayer has decided that the size of the video file should be changed
  // This indicates either a scaling has taken place (which we didn't ask for) or it has
  // found an aspect ratio parameter from the file, and is changing the frame size based
  // on that.
  if (m_sourceWidth == desired_width && m_sourceHeight == desired_height)
    return ;

  // mplayer is scaling in one or both directions.  We must alter our Source Pixel Ratio
  float imageFrameRatio = (float)m_sourceWidth / m_sourceHeight;

  // OK, most sources will be correct now, except those that are intended
  // to be displayed on non-square pixel based output devices (ie PAL or NTSC TVs)
  // This includes VCD, SVCD, and DVD (and possibly others that we are not doing yet)
  // For this, we can base the pixel ratio on the pixel ratios of PAL and NTSC,
  // though we will need to adjust for anamorphic sources (ie those whose
  // output frame ratio is not 4:3) and for SVCDs which have 2/3rds the
  // horizontal resolution of the default NTSC or PAL frame sizes

  // The following are the defined standard ratios for PAL and NTSC pixels
  // NOTE: These aren't technically (in terms of BT601) correct - the commented values are,
  //       but it seems that many DVDs nowadays are mastered incorrectly, so two wrongs
  //       may indeed make a right.  The "wrong" values here ensure the output frame is
  //       4x3 (or 16x9)
  const float PALPixelRatio = 16.0f / 15.0f;      // 128.0f / 117.0f;
  const float NTSCPixelRatio = 8.0f / 9.0f;       // 4320.0f / 4739.0f;

  // Calculate the correction needed for anamorphic sources
  float Non4by3Correction = m_sourceFrameRatio / (4.0f / 3.0f);

  // Finally, check for a VCD, SVCD or DVD frame size as these need special aspect ratios
  if (m_sourceWidth == 352)
  { // VCD?
    if (m_sourceHeight == 240) // NTSC
      m_sourceFrameRatio = imageFrameRatio * NTSCPixelRatio;
    if (m_sourceHeight == 288) // PAL
      m_sourceFrameRatio = imageFrameRatio * PALPixelRatio;
  }
  if (m_sourceWidth == 480)
  { // SVCD?
    if (m_sourceHeight == 480) // NTSC
      m_sourceFrameRatio = imageFrameRatio * 3.0f / 2.0f * NTSCPixelRatio * Non4by3Correction;
    if (m_sourceHeight == 576) // PAL
      m_sourceFrameRatio = imageFrameRatio * 3.0f / 2.0f * PALPixelRatio * Non4by3Correction;
  }
  if (m_sourceWidth == 720)
  { // DVD?
    if (m_sourceHeight == 480) // NTSC
      m_sourceFrameRatio = imageFrameRatio * NTSCPixelRatio * Non4by3Correction;
    if (m_sourceHeight == 576) // PAL
      m_sourceFrameRatio = imageFrameRatio * PALPixelRatio * Non4by3Correction;
  }
}

void CBaseRenderer::ManageRenderArea()
{
  m_movedInDepth = false; // (Hades)
  m_sourceRect.x1 = 0.0f;
  m_sourceRect.y1 = 0.0f;
  m_sourceRect.x2 = (float)m_sourceWidth;
  m_sourceRect.y2 = (float)m_sourceHeight;

  // Hades: the part of the picture that the file says is shown (ContainerCrop.h), in 2D
  m_cropShown = {};
  if (m_crop.Any() && CONF_FLAGS_STEREO_MODE_MASK(m_iFlags) == 0 &&
      KODI::CONTAINER_CROP::Leaves(m_crop, static_cast<int>(m_sourceWidth),
                                   static_cast<int>(m_sourceHeight)))
  {
    m_cropShown = m_crop;
    m_sourceRect.x1 = static_cast<float>(m_crop.left);
    m_sourceRect.y1 = static_cast<float>(m_crop.top);
    m_sourceRect.x2 = static_cast<float>(static_cast<int>(m_sourceWidth) - m_crop.right);
    m_sourceRect.y2 = static_cast<float>(static_cast<int>(m_sourceHeight) - m_crop.bottom);
  }

  unsigned int stereo_mode  = CONF_FLAGS_STEREO_MODE_MASK(m_iFlags);
  auto stereo_view = CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoView();

  if(CONF_FLAGS_STEREO_CADENCE(m_iFlags) == CONF_FLAGS_STEREO_CADANCE_RIGHT_LEFT)
  {
    if (stereo_view == RenderStereoView::LEFT)
      stereo_view = RenderStereoView::RIGHT;
    else if (stereo_view == RenderStereoView::RIGHT)
      stereo_view = RenderStereoView::LEFT;
  }

  switch(stereo_mode)
  {
    case CONF_FLAGS_STEREO_MODE_TAB:
      if (stereo_view == RenderStereoView::LEFT)
        m_sourceRect.y2 *= 0.5f;
      else if (stereo_view == RenderStereoView::RIGHT)
        m_sourceRect.y1 += m_sourceRect.y2*0.5f;
      break;

    case CONF_FLAGS_STEREO_MODE_SBS:
      if (stereo_view == RenderStereoView::LEFT)
        m_sourceRect.x2 *= 0.5f;
      else if (stereo_view == RenderStereoView::RIGHT)
        m_sourceRect.x1 += m_sourceRect.x2*0.5f;
      break;

    default:
      break;
  }

  const float inputFrameRatio = GetAspectRatio() * CDisplaySettings::GetInstance().GetPixelRatio();
  // Hades (3.0): in the shape of the user's screen (windowing/ScreenShape.h), which the view window has in it, but for a
  // picture that goes out as it is and does not go in with nothing of it lost, or made smaller as the user asked
  const CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  const bool shape = gfx.GetScreenShape().Any() && gfx.IsFullScreenVideo() && !gfx.IsCalibrating();
  const bool asItIs = LeavesPictureAsItIs();
  if (!shape || !asItIs || stereo_mode != 0)
    m_nativeFit = KODI::WINDOWING::SCREEN_SHAPE::NativeFit::NONE;
  m_shaped = shape && (!asItIs || (stereo_mode == 0 && IntoShape(inputFrameRatio)));
  const CRect newRect = shape && !m_shaped ? gfx.GetWholeViewWindow() : gfx.GetViewWindow();
  if (newRect.Width() != m_viewRect.Width() || newRect.Height() != m_viewRect.Height())
    CLog::Log(LOGDEBUG, "CBaseRenderer::ManageRenderArea: viewRect {:.0f}x{:.0f} -> {:.0f}x{:.0f}",
              m_viewRect.Width(), m_viewRect.Height(), newRect.Width(), newRect.Height());
  m_viewRect = newRect;
  if (m_nativeFit == KODI::WINDOWING::SCREEN_SHAPE::NativeFit::MOVED)
  {
    m_activeAreaOn = false;
    m_destRect = m_nativeDest;
    CutTo(m_viewRect);
    ReorderDrawPoints();
    return;
  }
  // Hades: the zoom to the active area of a Dolby Vision video, where it is asked and drawn
  // (ActiveAreaZoom.h); Kodi's own place otherwise, as before
  if (ZoomToActiveArea(stereo_mode, inputFrameRatio))
  {
    MoveInDepth(); // (Hades: ... and the depth of the whole 3D picture, of one in the shape of the screen)
    return;
  }
  CalcNormalRenderRect(m_viewRect.x1, m_viewRect.y1, m_viewRect.Width(), m_viewRect.Height(),
                       inputFrameRatio, CDisplaySettings::GetInstance().GetZoomAmount(),
                       CDisplaySettings::GetInstance().GetVerticalShift());
  // Hades: the depth of the whole 3D picture (StereoPictureDepth.h)
  MoveInDepth();
}

ACTIVEAREA::Decision CBaseRenderer::FilmForShape(unsigned int stereoMode, int width, int height) const
{
  const auto free = [this](const KODI::SUBTITLES::BARS::CBarsHysteresis& bars)
  { return m_barsMeasured && bars.Now().height == static_cast<int>(m_sourceHeight) ? bars.Free() : -1; };
  return ACTIVEAREA::ForShape(stereoMode != 0 ? ACTIVEAREA::Decision{} : m_activeArea, width, height,
                              free(m_subtitleBarsTop), free(m_subtitleBars));
}

bool CBaseRenderer::IntoShape(float inputFrameRatio)
{
  using ACTIVEAREA::NativeWay;
  using KODI::WINDOWING::SCREEN_SHAPE::NativeFit;
  const CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  const CDisplaySettings& display = CDisplaySettings::GetInstance();
  const NativeFit before = m_nativeFit;
  const CRect was = m_nativeDest;
  const CRect view = gfx.GetViewWindow(), frame = gfx.GetWholeViewWindow();
  const bool own = m_videoSettings.m_ViewMode == ViewModeNormal && display.GetZoomAmount() == 1.0f &&
                   display.GetPixelRatio() == 1.0f && display.GetVerticalShift() == 0.0f && !display.IsNonLinearStretched();
  // the film in its picture, as for every other one; and all of the picture with a view mode of the user's, with a disc
  // menu over it, and where the file itself says what is shown of it
  CRect film = m_sourceRect;
  bool known = m_renderOrientation == 0 && view.Width() > 0.0f && view.Height() > 0.0f;
  if (known && own && !m_activeAreaMenu && !m_cropShown.Any())
  {
    const ACTIVEAREA::Decision found =
        FilmForShape(0, static_cast<int>(m_sourceWidth), static_cast<int>(m_sourceHeight));
    if (found.Zoom())
      film = CRect(static_cast<float>(found.area.x1), static_cast<float>(found.area.y1),
                   static_cast<float>(found.area.x2), static_cast<float>(found.area.y2));
    else
      known = ACTIVEAREA::WhyOf(found.why, nullptr) == ACTIVEAREA::Why::WHOLE;
  }
  if (!known)
    m_nativeFit = NativeFit::UNKNOWN;
  else
  {
    CRect comes, fits;
    CalcDestRect(frame.x1, frame.y1, frame.Width(), frame.Height(), inputFrameRatio, display.GetZoomAmount(),
                 display.GetVerticalShift(), comes);
    CalcDestRect(view.x1, view.y1, view.Width(), view.Height(),
                 inputFrameRatio * (film.Width() / m_sourceRect.Width()) / (film.Height() / m_sourceRect.Height()),
                 display.GetZoomAmount(), display.GetVerticalShift(), fits);
    const ACTIVEAREA::NativePlace place = ACTIVEAREA::ForNative(comes, fits, view, frame, m_sourceRect, film, own);
    m_nativeDest = place.dest;
    m_nativeFit = place.way == NativeWay::THERE    ? NativeFit::THERE
                  : place.way == NativeWay::MOVED  ? NativeFit::MOVED
                  : place.way == NativeWay::LARGER ? NativeFit::LARGER
                  : !gfx.GetScreenShape().smaller  ? NativeFit::STAYS
                  : SmallerNotSmooth()             ? NativeFit::NOT_SMOOTH
                                                   : NativeFit::SMALLER;
  }
  if (m_nativeFit != before || (m_nativeFit == NativeFit::MOVED && m_nativeDest != was))
  {
    if (m_nativeFit == NativeFit::MOVED)
      CLog::Log(LOGINFO,
                "Screen shape: the film of native Dolby Vision goes in at the size at which it comes: its picture is drawn "
                "{}x{} at {},{}",
                m_nativeDest.Width(), m_nativeDest.Height(), m_nativeDest.x1, m_nativeDest.y1);
    else
      CLog::Log(LOGINFO, "Screen shape: the film of native Dolby Vision {}",
                KODI::WINDOWING::SCREEN_SHAPE::NativeWords(m_nativeFit));
  }
  return m_nativeFit == NativeFit::LARGER || m_nativeFit == NativeFit::SMALLER;
}

bool CBaseRenderer::ZoomToActiveArea(unsigned int stereoMode, float inputFrameRatio)
{
  ACTIVEAREA::Decision zoom = m_activeArea;
  const CRect view = m_viewRect;
  int width = static_cast<int>(m_sourceWidth);
  int height = static_cast<int>(m_sourceHeight);
  // (3.0) the shape of the user's screen: the area of the metadata, or what the bars of the picture leave. Of a 3D video,
  // of the picture of each eye: its bars are at the top of the first picture and at the bottom of the second, or at both
  // ends of the rows that they share
  if (m_shaped)
  {
    if (stereoMode != 0)
    {
      width = static_cast<int>(m_sourceRect.Width());
      height = static_cast<int>(m_sourceRect.Height());
    }
    zoom = FilmForShape(stereoMode, width, height);
  }
  else if (zoom.byShape && !LeavesPictureAsItIs())
    // (a video beside the menus, which are in the shape themselves)
    zoom = {};
  // (not asked: the setting is off, or no picture was presented with it on; and nothing to place
  // on before the view is known)
  if ((!zoom.asked && !m_activeAreaOn) || view.Width() <= 0.0f || view.Height() <= 0.0f)
  {
    m_activeAreaOn = false;
    return false;
  }

  // why it is not drawn now (a fixed text), else the place of the whole picture (and Kodi's own)
  const char* off = nullptr;
  CRect dest;
  CRect whole;
  const CDisplaySettings& display = CDisplaySettings::GetInstance();
  if (!zoom.asked)
    off = ACTIVEAREA::OFF_SETTING;
  else if (zoom.byShape && !m_shaped)
    off = ACTIVEAREA::OFF_AS_IT_IS;
  else if (!zoom.Zoom())
    off = zoom.why ? zoom.why : ACTIVEAREA::OFF_WHOLE;
  else if (zoom.width != width || zoom.height != height)
    off = ACTIVEAREA::OFF_SIZE;
  else if (m_cropShown.Any())
    off = ACTIVEAREA::OFF_CROPPED;
  else if ((stereoMode != 0 && !m_shaped) || m_renderOrientation != 0)
    off = ACTIVEAREA::OFF_3D;
  else if (m_videoSettings.m_ViewMode != ViewModeNormal || display.GetZoomAmount() != 1.0f ||
           display.GetPixelRatio() != 1.0f || display.GetVerticalShift() != 0.0f ||
           display.IsNonLinearStretched())
    off = ACTIVEAREA::OFF_VIEW_MODE;
  else if (m_activeAreaMenu)
    off = ACTIVEAREA::OFF_MENU;
  else
  {
    // Kodi's places for the whole picture and for a picture of the area's shape, in the view
    CRect fitted;
    CalcDestRect(view.x1, view.y1, view.Width(), view.Height(), inputFrameRatio, 1.0f, 0.0f, whole);
    const float areaRatio =
        inputFrameRatio *
        (static_cast<float>(zoom.area.Width()) / static_cast<float>(width)) /
        (static_cast<float>(zoom.area.Height()) / static_cast<float>(height));
    CalcDestRect(view.x1, view.y1, view.Width(), view.Height(), areaRatio, 1.0f, 0.0f, fitted);
    if (zoom.byShape)
    {
      const double ratio = static_cast<double>(fitted.Width()) / static_cast<double>(fitted.Height());
      fitted = ACTIVEAREA::AsWide(fitted, view, ratio, zoom.area.Height());
    }
    if (!ACTIVEAREA::PlaceForArea(fitted, whole, width, height, zoom.area, dest))
      off = ACTIVEAREA::OFF_NOT_LARGER;
  }

  // the log: a line when it starts, changes or stops, or why it is not drawn when that changes
  auto& said = m_activeAreaLogged;
  const bool on = off == nullptr;
  if (!said.said || said.on != on || (on && (!(said.area == zoom.area) || said.dest != dest)) ||
      (!on && said.off != off))
  {
    // (Hades: and the player information is told the same, ACTIVEAREA::Shown)
    ACTIVEAREA::Shown shown;
    shown.asked = true;
    shown.on = on;
    shown.off = off;
    if (on)
    {
      const ACTIVEAREA::Area& a = zoom.area;
      shown.area = a;
      shown.width = zoom.width;
      shown.height = zoom.height;
      shown.ratio = static_cast<double>(inputFrameRatio) * a.Width() / zoom.width /
                    (static_cast<double>(a.Height()) / zoom.height);
      shown.factor =
          static_cast<double>(dest.Width()) / static_cast<double>(std::max(1.0f, whole.Width()));
      CLog::Log(LOGINFO,
                "Active area zoom: {}: the area {}x{} at {},{} of the {}x{} picture ({:.2f}:1), "
                "taken {}, fits the screen {}x{} at {},{}: the whole picture is drawn {}x{} at "
                "{},{}, {:.3f} times as wide as at Kodi's own place",
                said.said && said.on ? "changed" : "on", a.Width(), a.Height(), a.x1, a.y1,
                zoom.width, zoom.height, shown.ratio, zoom.how ? zoom.how : "", view.Width(),
                view.Height(), view.x1, view.y1, dest.Width(), dest.Height(), dest.x1, dest.y1,
                shown.factor);
    }
    else if (said.said && said.on)
      CLog::Log(LOGINFO, "Active area zoom: off: {}{}{}", off,
                zoom.asked && zoom.how ? ", taken " : "", zoom.asked && zoom.how ? zoom.how : "");
    else
      CLog::Log(LOGINFO, "Active area zoom: not used: {}", off);
    said.said = true;
    said.on = on;
    said.area = zoom.area;
    said.dest = dest;
    said.off = off;
    ACTIVEAREA::SetShown(shown);
  }

  m_activeAreaOn = on;
  if (!on)
    return false;
  m_destRect = dest;
  // (the bars of one eye do not go over the picture of the other)
  if (stereoMode != 0)
  {
    const CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
    const RESOLUTION_INFO eye = gfx.GetResInfo();
    CutTo(CRect(0.0f, 0.0f, static_cast<float>(eye.iWidth), static_cast<float>(eye.iHeight)));
  }
  ClipRenderRect(view.x1, view.y1, view.Width(), view.Height());
  return true;
}

EShaderFormat CBaseRenderer::GetShaderFormat()
{
  EShaderFormat ret = SHADER_NONE;

  // clang-format off
  if (m_format == AV_PIX_FMT_YUV420P ||
      m_format == AV_PIX_FMT_YUV422P ||
      m_format == AV_PIX_FMT_YUV444P)
    ret = SHADER_YV12;
  else if (m_format == AV_PIX_FMT_YUV420P9 ||
           m_format == AV_PIX_FMT_YUV422P9 ||
           m_format == AV_PIX_FMT_YUV444P9)
    ret = SHADER_YV12_9;
  else if (m_format == AV_PIX_FMT_YUV420P10 ||
           m_format == AV_PIX_FMT_YUV422P10 ||
           m_format == AV_PIX_FMT_YUV444P10)
    ret = SHADER_YV12_10;
  else if (m_format == AV_PIX_FMT_YUV420P12 ||
           m_format == AV_PIX_FMT_YUV422P12 ||
           m_format == AV_PIX_FMT_YUV444P12)
    ret = SHADER_YV12_12;
  else if (m_format == AV_PIX_FMT_YUV420P14 ||
           m_format == AV_PIX_FMT_YUV422P14 ||
           m_format == AV_PIX_FMT_YUV444P14)
    ret = SHADER_YV12_14;
  else if (m_format == AV_PIX_FMT_YUV420P16 ||
           m_format == AV_PIX_FMT_YUV422P16 ||
           m_format == AV_PIX_FMT_YUV444P16)
    ret = SHADER_YV12_16;
  else if (m_format == AV_PIX_FMT_NV12)
    ret = SHADER_NV12;
  else if (m_format == AV_PIX_FMT_YUYV422)
    ret = SHADER_YUY2;
  else if (m_format == AV_PIX_FMT_UYVY422)
    ret = SHADER_UYVY;
  // clang-format on
  else
    CLog::Log(LOGERROR, "CBaseRenderer::GetShaderFormat - unsupported format {}",
              m_format == AV_PIX_FMT_NONE ? "none" : av_get_pix_fmt_name(m_format));

  return ret;
}

int CBaseRenderer::Stretch43()
{
  return CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_VIDEOPLAYER_STRETCH43);
}

void CBaseRenderer::SetViewMode(int viewMode)
{
  if (viewMode < ViewModeNormal || viewMode > ViewModeZoom110Width)
    viewMode = ViewModeNormal;

  m_videoSettings.m_ViewMode = viewMode;

  // get our calibrated full screen resolution
  RESOLUTION_INFO info = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
  float screenWidth  = (float)(info.Overscan.right  - info.Overscan.left);
  float screenHeight = (float)(info.Overscan.bottom - info.Overscan.top);

  // and the source frame ratio
  float sourceFrameRatio = GetAspectRatio();

  bool is43 = (sourceFrameRatio < 8.f/(3.f*sqrt(3.f)) &&
              m_videoSettings.m_ViewMode == ViewModeNormal);
  // Hades: (the renderer may have it from the picture profile of the video)
  const int stretch43 = is43 ? Stretch43() : ViewModeNormal;

  // Splitres scaling factor
  float xscale = (float)info.iScreenWidth  / (float)info.iWidth;
  float yscale = (float)info.iScreenHeight / (float)info.iHeight;

  screenWidth   *= xscale;
  screenHeight  *= yscale;

  CDisplaySettings::GetInstance().SetVerticalShift(0.0f);
  CDisplaySettings::GetInstance().SetNonLinearStretched(false);

  if (m_videoSettings.m_ViewMode == ViewModeZoom ||
       (is43 && stretch43 == ViewModeZoom))
  { // zoom image so no black bars
    CDisplaySettings::GetInstance().SetPixelRatio(1.0);
    // calculate the desired output ratio
    float outputFrameRatio = sourceFrameRatio * CDisplaySettings::GetInstance().GetPixelRatio() / info.fPixelRatio;
    // now calculate the correct zoom amount.  First zoom to full height.
    float newHeight = screenHeight;
    float newWidth = newHeight * outputFrameRatio;
    CDisplaySettings::GetInstance().SetZoomAmount(newWidth / screenWidth);
    if (newWidth < screenWidth)
    { // zoom to full width
      newWidth = screenWidth;
      newHeight = newWidth / outputFrameRatio;
      CDisplaySettings::GetInstance().SetZoomAmount(newHeight / screenHeight);
    }
  }
  else if (m_videoSettings.m_ViewMode == ViewModeStretch4x3)
  { // stretch image to 4:3 ratio
    CDisplaySettings::GetInstance().SetZoomAmount(1.0);
    // now we need to set CDisplaySettings::GetInstance().GetPixelRatio() so that
    // fOutputFrameRatio = 4:3.
    CDisplaySettings::GetInstance().SetPixelRatio((4.0f / 3.0f) / sourceFrameRatio);
  }
  else if (m_videoSettings.m_ViewMode == ViewModeWideZoom ||
           (is43 && stretch43 == ViewModeWideZoom))
  { // super zoom
    float stretchAmount = (screenWidth / screenHeight) * info.fPixelRatio / sourceFrameRatio;
    CDisplaySettings::GetInstance().SetPixelRatio(pow(stretchAmount, float(2.0/3.0)));
    CDisplaySettings::GetInstance().SetZoomAmount(
        pow(stretchAmount, float((stretchAmount < 1.0f) ? -1.0 / 3.0 : 1.0 / 3.0)));
    CDisplaySettings::GetInstance().SetNonLinearStretched(true);
  }
  else if (m_videoSettings.m_ViewMode == ViewModeStretch16x9 ||
            m_videoSettings.m_ViewMode == ViewModeStretch16x9Nonlin ||
           (is43 && (stretch43 == ViewModeStretch16x9 || stretch43 == ViewModeStretch16x9Nonlin)))
  { // stretch image to 16:9 ratio
    CDisplaySettings::GetInstance().SetZoomAmount(1.0);
    // stretch to the limits of the 16:9 screen.
    // incorrect behaviour, but it's what the users want, so...
    CDisplaySettings::GetInstance().SetPixelRatio((screenWidth / screenHeight) * info.fPixelRatio / sourceFrameRatio);
    bool nonlin = (is43 && stretch43 == ViewModeStretch16x9Nonlin) ||
                  m_videoSettings.m_ViewMode == ViewModeStretch16x9Nonlin;
    CDisplaySettings::GetInstance().SetNonLinearStretched(nonlin);
  }
  else  if (m_videoSettings.m_ViewMode == ViewModeOriginal)
  { // zoom image so that the height is the original size
    CDisplaySettings::GetInstance().SetPixelRatio(1.0);
    // get the size of the media file
    // calculate the desired output ratio
    float outputFrameRatio = sourceFrameRatio * CDisplaySettings::GetInstance().GetPixelRatio() / info.fPixelRatio;
    // now calculate the correct zoom amount.  First zoom to full width.
    float newHeight = screenWidth / outputFrameRatio;
    if (newHeight > screenHeight)
    { // zoom to full height
      newHeight = screenHeight;
    }
    // now work out the zoom amount so that no zoom is done
    // (Hades: of the height shown, where the file shows a part of the picture, ContainerCrop.h)
    const float shownHeight{static_cast<float>(
        KODI::CONTAINER_CROP::ShownHeight(m_crop, static_cast<int>(m_sourceHeight)))};
    CDisplaySettings::GetInstance().SetZoomAmount(shownHeight / newHeight);
  }
  else if (m_videoSettings.m_ViewMode == ViewModeCustom)
  {
    CDisplaySettings::GetInstance().SetZoomAmount(m_videoSettings.m_CustomZoomAmount);
    CDisplaySettings::GetInstance().SetPixelRatio(m_videoSettings.m_CustomPixelRatio);
    CDisplaySettings::GetInstance().SetNonLinearStretched(m_videoSettings.m_CustomNonLinStretch);
    CDisplaySettings::GetInstance().SetVerticalShift(m_videoSettings.m_CustomVerticalShift);
  }
  else if (m_videoSettings.m_ViewMode == ViewModeZoom120Width)
  {
    float fitHeightZoom = sourceFrameRatio * screenHeight / (info.fPixelRatio * screenWidth);
    CDisplaySettings::GetInstance().SetPixelRatio(1.0f);
    CDisplaySettings::GetInstance().SetZoomAmount(fitHeightZoom < 1.0f ? 1.0f : (fitHeightZoom > 1.2f ? 1.2f : fitHeightZoom));
  }
  else if (m_videoSettings.m_ViewMode == ViewModeZoom110Width)
  {
    float fitHeightZoom = sourceFrameRatio * screenHeight / (info.fPixelRatio * screenWidth);
    CDisplaySettings::GetInstance().SetPixelRatio(1.0f);
    CDisplaySettings::GetInstance().SetZoomAmount(fitHeightZoom < 1.0f ? 1.0f : (fitHeightZoom > 1.1f ? 1.1f : fitHeightZoom));
  }
  else // if (CMediaSettings::GetInstance().GetCurrentVideoSettings().m_ViewMode == ViewModeNormal)
  {
    CDisplaySettings::GetInstance().SetPixelRatio(1.0);
    CDisplaySettings::GetInstance().SetZoomAmount(1.0);
  }

  //@TODO
  m_videoSettings.m_CustomZoomAmount = CDisplaySettings::GetInstance().GetZoomAmount();
  m_videoSettings.m_CustomPixelRatio = CDisplaySettings::GetInstance().GetPixelRatio();
  m_videoSettings.m_CustomNonLinStretch = CDisplaySettings::GetInstance().IsNonLinearStretched();
  m_videoSettings.m_CustomVerticalShift = CDisplaySettings::GetInstance().GetVerticalShift();
}

void CBaseRenderer::MarkDirty()
{
  CServiceBroker::GetGUI()->GetWindowManager().MarkDirty(m_destRect);
}

void CBaseRenderer::EnableAlwaysClip()
{
  m_alwaysClip = true;
}

void CBaseRenderer::SetVideoSettings(const CVideoSettings &settings)
{
  m_videoSettings = settings;
}

void CBaseRenderer::SettingOptionsRenderMethodsFiller(
    const std::shared_ptr<const CSetting>& setting,
    std::vector<IntegerSettingOption>& list,
    int& current)
{
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13416),
                    RENDER_METHOD_AUTO);

#ifdef HAS_DX
  list.push_back(IntegerSettingOption(
      CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(16319), RENDER_METHOD_DXVA));
  list.push_back(
      IntegerSettingOption(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13431),
                           RENDER_METHOD_D3D_PS));
  list.push_back(
      IntegerSettingOption(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13419),
                           RENDER_METHOD_SOFTWARE));
#endif
}
