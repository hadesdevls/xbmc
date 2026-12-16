/*
 *  Copyright (C) 2026-present Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: HDR at more than 8 bits on NVIDIA graphics that send RGB at 8 bits at most over HDMI
// (videoscreen.hadeshdrmorebits). nvidia-modeset decides it in the mode set of an HDR video, by a
// parameter of its own that this writes before that mode set (CWinSystemGbm::QueueLinkDepth()):
// hades_hdr_ycbcr422 of driver 580 (YCbCr 4:2:2 at 10 bits on GeForce GTX 10 and TITAN V) and
// hades_turing_12bpc of driver 615 (12 bits on GeForce GTX 16 and RTX 20 where the mode fits). A GPU
// that sends RGB at more than 8 bits over HDMI is touched by neither: the driver checks it. Off,
// both are written off, which is how the driver starts.

#include "utils/log.h"

#include <array>
#include <fstream>
#include <string>

#include <unistd.h>

namespace KODI::WINDOWING::GBM::HDR_MORE_BITS
{
inline constexpr std::array<const char*, 2> PARAMETERS{
    "/sys/module/nvidia_modeset/parameters/hades_hdr_ycbcr422",
    "/sys/module/nvidia_modeset/parameters/hades_turing_12bpc"};

//! Whether the driver in use has one of them, writable (the setting is shown)
inline bool Supported()
{
  for (const char* path : PARAMETERS)
    if (access(path, W_OK) == 0)
      return true;
  return false;
}

//! Each of them that the driver has is written on or off, where it is not so already
inline void Apply(bool on)
{
  const std::string want{on ? "Y" : "N"};
  for (const char* path : PARAMETERS)
  {
    if (access(path, W_OK) != 0)
      continue;
    std::string now;
    {
      std::ifstream in(path);
      in >> now;
    }
    if (now == want)
      continue;
    std::ofstream out(path);
    out << want;
    out.close();
    if (!out)
      CLog::Log(LOGWARNING, "HDR output: {} could not be set to {}", path, want);
    else
      CLog::Log(LOGINFO,
                "HDR output: {} set to {}: more than 8 bits where the graphics send RGB at 8 bits "
                "at most is {} (videoscreen.hadeshdrmorebits)",
                path, want, on ? "on" : "off");
  }
}
} // namespace KODI::WINDOWING::GBM::HDR_MORE_BITS
