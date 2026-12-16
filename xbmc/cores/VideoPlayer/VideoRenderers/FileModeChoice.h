/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

namespace VIDEOPLAYER
{

/*!
 * \brief Hades: whether a picture that keeps the renderer (its parameters are those of the
 *        picture before) has the display mode chosen again (CRenderManager::Configure(), which
 *        then triggers CRenderManager::UpdateResolution())
 *
 * As in Kodi, when its frame rate or whether it is progressive changed. And the first picture of a
 * file opened while another one played (no mode chosen for it yet: CRenderManager::NewFile()),
 * whose video stream goes out natively in Dolby Vision (nativeDVIntent, from SetNativeDVStream()):
 * its pictures can have every parameter of the ones before (a Dolby Vision video that could not go
 * out natively, or an HDR10 one of the same size and rate), so nothing chose the mode that native
 * output needs (3840x2160 where the refresh rate is not adjusted, as UpdateResolution() picks it),
 * and the video stayed on the ordinary output. Only a flag is set, as for a change of frame rate:
 * the choice is made by the thread that draws, never asked for synchronously from the thread of
 * the player (that could hang Kodi if playback were stopped at that moment).
 *
 * This function only decides.
 */
inline bool ModeChosenAgain(bool fpsChanged,
                            bool progressiveChanged,
                            bool fileModeChosen,
                            int nativeDVIntent)
{
  return fpsChanged || progressiveChanged || (!fileModeChosen && nativeDVIntent > 0);
}

} // namespace VIDEOPLAYER
