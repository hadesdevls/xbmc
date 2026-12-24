/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/LimitedRange.h"

namespace KODI
{
namespace RENDERING
{
namespace GLES
{

/*!
 * \brief Hades: what the window's buffer is cleared to before the picture of a frame whose GUI is
 *        composited over it (CWinSystemGbmGLESContext::EndGuiComposite()), in each channel
 *
 * The picture is drawn by RenderEx() without its black bars (Kodi draws them in the GUI pass,
 * DrawBlackBars(), which the composite leaves out), so the clear is what the bars are. Where the
 * composite encodes limited range (KODI_LIMITED_RANGE, into PQ, HLG or SDR of BT.2020), that is the
 * black of that range at the depth of the output (codeBits; 0: full range), as Kodi draws the bars
 * of SDR there; a clear to 0 put the bars below black. Where the GUI has a plane of its own
 * (the picture on the video plane), the buffer is the GUI plane, blended over the picture by the
 * display: it stays transparent black, or the black of the range would be added to the picture.
 */
constexpr float GuiCompositeClearBlack(int codeBits, bool guiPlaneOfItsOwn)
{
  return codeBits && !guiPlaneOfItsOwn ? KODI::UTILS::LIMITED_RANGE::Of(codeBits).black : 0.0f;
}

} // namespace GLES
} // namespace RENDERING
} // namespace KODI
