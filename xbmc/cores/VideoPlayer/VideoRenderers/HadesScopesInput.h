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
} // namespace HADES_SCOPES
