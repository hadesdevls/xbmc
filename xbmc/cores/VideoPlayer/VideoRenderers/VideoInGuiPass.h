/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

namespace KODI::RENDERING
{
/*!
 * \brief Hades: whether the video of a frame is drawn in the GUI pass, under the GUI.
 *
 * A renderer whose video the window system puts under a composited GUI (HDR passed through, SDR in
 * a wide container) is no GUI layer: it draws the video after the GUI pass, in RenderEx(), onto the
 * window's buffer, and the GUI goes over it from its FBO (CApplication::Render()). In a frame whose
 * GUI pass runs and is not composited (CWinSystemBase::GuiPassUncomposited(): BeginGuiComposite()
 * failed, or the composite was turned off before the renderer was configured again), the GUI is
 * drawn into the window's buffer itself, and a video drawn after it covers it: the OSD and the
 * menus over the picture are gone for as long as that lasts. Such a frame draws the video in the
 * GUI pass instead, under the GUI, as Kodi drew a video before the GUI was composited: the GUI is
 * seen, in colours that are not converted for the output.
 *
 * \param guiLayer the renderer draws its video in the GUI pass (CBaseRenderer::IsGuiLayer())
 * \param underComposite its video is drawn after the pass because the GUI is composited over it
 *        (CBaseRenderer::UnderGuiComposite()): not a plane or an output of its own
 * \param passUncomposited the GUI pass of this frame runs and is not composited
 */
constexpr bool VideoInGuiPass(bool guiLayer, bool underComposite, bool passUncomposited)
{
  return guiLayer || (underComposite && passUncomposited);
}
} // namespace KODI::RENDERING
