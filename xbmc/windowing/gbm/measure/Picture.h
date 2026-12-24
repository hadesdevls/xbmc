/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Calibration.h"

#include <memory>
#include <string>

struct dvbridge_lut;
struct dvbridge_lut_chain;

namespace KODI::WINDOWING::GBM::MEASURE
{

/*!
 * \brief Hades: what is on the screen while a display is measured: a window of one colour in the middle, on black, and
 *        the corrections that are being tried over it
 *
 * It is drawn as the last steps of the colour of a black video that plays (CWinSystemGbmGLESContext::Measure()): by the
 * shaders, the framebuffers and the signal of a film, and with the corrections read from the same text that is written
 * to their files. So what is measured is what a film gets. Never changed once it is given: another one takes its place.
 */
struct Picture
{
  Patch patch;
  std::shared_ptr<const dvbridge_lut> greys; //!< the corrections of the last IBench::Take(); null: none
  std::shared_ptr<const dvbridge_lut> cube;
  bool hdr = false; //!< its signal is that of HDR10
  unsigned int number = 0; //!< every one that is given has a greater one
};

//! A correction as the renderers take it, from the text of its file; null, and why, where it is not one
std::shared_ptr<const dvbridge_lut> LutOf(const std::string& text, std::string& why);

//! The step of a chain that draws the window, for the one who draws it to keep; null: no memory
std::shared_ptr<dvbridge_lut> MakeWindow();
//! ... as this picture has it, on an output of so many pixels
void PlaceWindow(dvbridge_lut& window, const Patch& patch, int width, int height);
//! ... and all the steps of the picture (which has to be there for as long as they are used)
void ChainOf(const Picture& picture, const dvbridge_lut& window, dvbridge_lut_chain& chain);

} // namespace KODI::WINDOWING::GBM::MEASURE
