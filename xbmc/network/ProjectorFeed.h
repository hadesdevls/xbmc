/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file
 * \brief Hades: network control of a home-cinema projector (ProjectorControl.h): what the player and
 *        the window system tell it, read by its own thread. Cheap where it is called: a store under a
 *        lock of its own. Nothing here uses Kodi.
 */

#include "ProjectorPolicy.h"
#include "ProjectorStereo.h"

#include <string>

namespace PROJECTOR
{

//! The control wants the bars of the picture measured (subtitles in the black bars measures them
//! too): set by the control, read by the renderer (any thread)
void SetBarsWanted(bool wanted);
bool BarsWanted();

//! A stream starts (CRenderManager::Configure()): what comes next is of another video
void FeedNewVideo();

/*!
 * \brief The picture presented (render thread, with BarsWanted()): the shape of its frame as Kodi
 *        shows it, its height in rows, the bar under its active picture (SubtitleBars.h: 0 none
 *        seen), how that bar was taken (nullptr: no bar), and whether the renderer measures bars at all
 */
void FeedPicture(double frameRatio, int height, int barRows, const char* barHow, bool measured);

//! The signal (the window system, twice a second): hades.src.hdrtype, hades.out.hdrtype, 3D output;
//! Hades: and the mode of the output (its size, refresh rate and layout, as the window system says
//! them: any text that changes when the mode does)
void FeedSignal(const std::string& source,
                const std::string& output,
                bool stereo,
                const std::string& mode = std::string());

//! Hades: ... and how a 3D picture is drawn that the display is told nothing of (with FeedSignal())
void FeedUntoldStereo(UntoldStereo stereo);

//! Hades: the control wants the gamut of the SDR picture (while it is on): set by the control, read
//! by the render thread
void SetGamutWanted(bool wanted);
bool GamutWanted();
//! Hades: the gamut of the SDR picture the video's renderer sends (render thread, at each picture
//! presented, with GamutWanted()): CBaseRenderer::SdrGamutOut(), 0 BT.709, 1 BT.2020, 2 DCI-P3
void FeedGamut(int gamut);

//! Hades: the band that the subtitles are kept in (ProjectorPolicy.h, SafeBand(): its shape, width to
//! a height of 1; 0 none): set by the control, read by the render thread (CRenderManager)
void SetSafeBand(double band);
double SafeBand();

//! where the shape comes from
enum class HowKind
{
  FRAME, //!< the shape of the frame: no bar
  LEVEL5, //!< a bar from the active area of Dolby Vision metadata
  MEASURED, //!< a bar measured on the pictures
};

struct Fed
{
  Shape shape;
  //! how the shape was found, for the log
  std::string how;
  HowKind howKind = HowKind::FRAME;
  Signal signal = Signal::NONE;
  //! Hades: the mode of the output (FeedSignal())
  std::string mode;
  //! Hades: a 3D picture that the display is told nothing of (FeedUntoldStereo())
  UntoldStereo untold = UntoldStereo::NONE;
  //! Hades: the gamut of the SDR picture (FeedGamut())
  int gamut = 0;
  //! seconds since the picture, the signal and the gamut were last told (a large value: never)
  double pictureAge = 1e9;
  double signalAge = 1e9;
  double gamutAge = 1e9;
};
Fed Read();

/*!
 * \brief The shape of a picture: its frame's shape, and a bar of barRows under it taken as one of
 *        the same height above it (a letterboxed picture is centred); known where a bar was taken,
 *        or where the frame is not 16:9 (ProjectorPolicy.h)
 */
Shape ShapeOf(double frameRatio, int height, int barRows, bool barTaken);

} // namespace PROJECTOR
