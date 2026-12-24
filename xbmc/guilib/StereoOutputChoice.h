/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "rendering/RenderSystemTypes.h"

namespace KODI::GUILIB::STEREO_OUTPUT
{
/*!
 * \brief (Hades) Whether the eyes of a side-by-side layout may be drawn one above the other, so
 * that a display that takes frame packing is sent it (CWinSystem::GetStereoOutputArrangement())
 *
 * Only in the automatic mode ("Same as movie"), where the layout drawn is the video's own and
 * Hades chooses how it goes out: frame packing keeps every line of both eyes, and nothing drawn
 * side by side can be sent as it. A layout that the user chose (the preferred 3D mode, the
 * choice when a 3D video starts, one picked while it plays, a key or a builtin) is drawn and
 * sent as it was chosen: side by side goes out side by side, with the HDMI signal of side by
 * side, also where the display takes frame packing, and stays so through seeks, stream changes
 * and the next video (issue #33).
 * \param wanted the layout to draw, the automatic mode resolved already
 * \param automatic it is the layout of the video, from the automatic mode
 */
constexpr bool MayDrawForFramePacking(RenderStereoMode wanted, bool automatic)
{
  return automatic && wanted == RenderStereoMode::SPLIT_VERTICAL;
}

/*!
 * \brief (Hades) Whether a split mode applied is said as frame packing: over/under drawn in place
 * of side by side because the display takes frame packing. The notification of the mode says
 * what goes to the display: "Over / Under" made users take a full side-by-side video for one
 * detected as over/under (issue #33).
 * \param applied the layout drawn
 * \param wanted the layout of the automatic mode, before the window system chose how to draw it
 */
constexpr bool DrawnForFramePacking(RenderStereoMode applied, RenderStereoMode wanted)
{
  return applied == RenderStereoMode::SPLIT_HORIZONTAL &&
         wanted == RenderStereoMode::SPLIT_VERTICAL;
}
} // namespace KODI::GUILIB::STEREO_OUTPUT
