/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// The input of the video analyser (HadesScopesService.h), for the window system alone: the bridge's
// headers come with its library.

#include "DVBridgeGLES.h"
#include "HadesScopesService.h"

#include <functional>

struct dvbridge_plain;

namespace HADES_SCOPES
{
/*!
 * \brief The render thread, where the bridge maps a picture that is not Dolby Vision to the output
 *        (CWinSystemGbmGLESContext::RenderPlainMapping(), RenderUpscaled()): its planes, before they are
 *        drawn. Nothing where the analyser is closed (one load of an atomic).
 * \param x0, y0, x1, y1 the part of the picture shown, in its samples
 */
void TapInput(const CDVBridgeGLES::Layer& layer,
              const dvbridge_plain& plain,
              double x0,
              double y0,
              double x1,
              double y1);

/*!
 * \brief The render thread, on native Dolby Vision output (and HDR10 sent through it), before a frame with
 *        nothing over its picture is drawn: whether this frame measures (Cadence, asked once a frame), so
 *        that its picture has to be there to read. Such a frame otherwise goes out packed as it is drawn, and
 *        exists as the transport only (GetCaptureFramebuffer()). It is composed as one that a screenshot waits
 *        for is: what is sent does not change with it. Nothing where the analyser is closed.
 * \param afterInput TapInput() was asked before, for the same picture in this frame
 * \param input TapAside() measures the input of this frame
 */
bool NeedsPicture(bool afterInput, bool input = false);
/*!
 * \brief Whether this frame reads the picture that the one before it was made as (render thread): its time is not only
 *        its own then
 */
bool ReadsPicture();

//! What the pictures drawn aside are asked for (TapAside())
struct AsideAsk
{
  //! the input is the picture of Dolby Vision as composed, which the bridge draws aside (Hades maps it:
  //! Low-Latency, as HDR10 to the display, to SDR)
  bool composed = false;
  //! the comparison: Compare::MEASURED draws the picture as the settings saved map it; the others are
  //! said without drawing anything
  Compare compare = Compare::NONE;
  Signal compareSignal; //!< (Compare::MEASURED) what that picture is in: full range
  bool compareSceneKept = false; //!< ... drawn with the profile's measurement of the scenes
  bool lowLatency = false; //!< the output is Dolby Vision Low-Latency, which Hades maps
  //! TapInput() (or NeedsPicture()) was asked before, for the same picture in this frame
  bool afterInput = false;
};

//! A picture drawn aside (CDVBridgeGLES::DrawAside())
using AsidePicture = CDVBridgeGLES::AsidePicture;

/*!
 * \brief The render thread, where the bridge draws a picture, outside the time of the frame's own work (after
 *        it, or before it begins on native output): in a frame that measures (Cadence, asked once a frame),
 *        draw is asked for the picture as composed (true) and for the one of the settings
 *        saved (false), which it draws aside (CDVBridgeGLES::DrawAside()) into a texture of RGB of 10-bit codes
 *        whose first row is the top; each is measured whole, with the GPU's time of drawing it. release lets
 *        go of what draw keeps for it, on the render thread, when the analyser closes. Nothing where the
 *        analyser is closed (the caller asks IsActive() first); nothing of the frame's picture changes.
 * \return true where anything was drawn aside (work of the GPU that is not the frame's own)
 */
bool TapAside(const AsideAsk& ask,
              const std::function<bool(bool composed, AsidePicture& picture)>& draw,
              const std::function<void()>& release);
} // namespace HADES_SCOPES
