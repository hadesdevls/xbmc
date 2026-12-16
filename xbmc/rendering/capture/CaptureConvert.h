/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{

struct CaptureResult;

//! \brief Fit an already-8-bit-BGRA capture to width x height, copying or
//! scaling only, with NO tonemap or color management: the output coding is
//! carried through verbatim. This is the Python RenderCapture contract (raw
//! output-coded bytes, HDR tags ignored) and the cheap path other consumers
//! reach when no conversion is needed. The buffer must hold width*height*4.
bool CaptureCopyBGRA8(const CaptureResult& result,
                      unsigned int width,
                      unsigned int height,
                      uint8_t* buffer);

//! \brief Convert a delivered capture to width x height 8-bit BGRA, tonemapping
//! HDR-tagged or high-depth captures to SDR (bookmark-thumbnail policy). (Hades: an HDR one as
//! CaptureToSdrCopy() maps it, coded in BT.709.)
//! Runs on the consumer's thread, never the render thread; the buffer must
//! hold width * height * 4 bytes.
bool CaptureToBGRA(const CaptureResult& result,
                   unsigned int width,
                   unsigned int height,
                   uint8_t* buffer);

//! \brief Hades: the peak, in cd/m2, that a PQ capture is tone mapped from: the MaxCLL of its
//! content where it is given and lower than the peak of its mastering display (a film mastered on
//! a 4000 cd/m2 display whose brightest pixel is 1000), else that peak; where neither is given,
//! 1000, the most usual mastering peak (swscale would take the whole range of PQ, 10000 cd/m2, and
//! darken the whole picture). A MaxCLL under 100 is taken as not given. 0 for a capture that is
//! not PQ.
//! \param[out] assumed true where the peak is not given and 1000 is taken
double CaptureSourcePeak(const CaptureResult& result, bool* assumed = nullptr);

//! \brief Hades: the SDR copy of an HDR (PQ or HLG) capture: at its own size, 8-bit BGRA, tone
//! mapped to SDR as the SDR output of Hades maps the picture (with the DV bridge: its BT.2390 curve
//! with the knee of ITU-R BT.2408, from the source peak of CaptureSourcePeak() to the reference
//! white of 203 cd/m2, dvbridge_sdr_tone_new(); without it, swscale's perceptual intent), the gamut
//! mapped perceptually to BT.709, and coded with the sRGB transfer, the coding that picture viewers
//! take for a picture without colour tags, as the SDR screenshots of Kodi are tagged. The buffer must hold
//! width * height * 4 bytes. Runs on the consumer's thread, never the render thread.
bool CaptureToSdrCopy(const CaptureResult& result, uint8_t* buffer);

} // namespace CAPTURE
} // namespace RENDERING
} // namespace KODI
