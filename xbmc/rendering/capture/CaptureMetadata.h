/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/iimage.h"

class CWinSystemBase;

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{

struct CaptureResult;

//! \brief H.273 description of what the display output shows right now.
ImageColorMetadata GetOutputColorMetadata(CWinSystemBase& winSystem);

//! \brief Hades: the HDR static metadata of the picture on the output
//! (CWinSystemBase::FillCaptureHdrMetadata()) into a PQ capture of it, as its tone mapping to SDR
//! needs them; the result is left as it is where the capture is not PQ or the window system does
//! not know them.
//! \return whether they were written
bool FillOutputHdrMetadata(CWinSystemBase& winSystem, CaptureResult& result);

} // namespace CAPTURE
} // namespace RENDERING
} // namespace KODI
