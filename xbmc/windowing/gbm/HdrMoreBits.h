/*
 *  Copyright (C) 2026-present Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: HDR at more than 8 bits on NVIDIA graphics where the driver would send it over HDMI in
// RGB at 8 bits (videoscreen.hadeshdrmorebits, on by default, and videoscreen.hadeshdrdeepcolour,
// off). nvidia-modeset decides it in the mode set of an HDR video from what NVKMS chose for the
// mode, which holds every limit of the link (FRL of the GPU, the connector and the display; the
// TMDS limits of the port and of the display; the depths of the GPU), by parameters of its own
// that this writes before that mode set (CWinSystemGbm::QueueLinkDepth()):
// - hades_hdr_ycbcr422: YCbCr 4:2:2 where NVKMS chose RGB at 8 bits over TMDS, at the clock of RGB
//   at 8 bits: at 12 bits with driver 620 (nvidia-open-kernel-modules-9063: GeForce GTX 16, RTX 20,
//   and newer cards at 3840x2160 and 50 or 60 Hz without an HDMI 2.1 link), at 10 bits with driver
//   580 (nvidia-legacy-open-9071: GeForce GTX 10, TITAN V). The video is 4:2:0: 4:2:2 keeps all of
//   its chroma.
// - hades_turing_12bpc (driver 620): RGB at 12 bits first, where the display takes 36-bit deep
//   colour and the mode fits TMDS so (nvidia-open-kernel-modules-9012: GeForce GTX 16 and RTX 20,
//   whose display engine has no 10 bits over HDMI). The link runs at 1.5 times the clock: a display
//   that declares it may still show nothing (issue 4: a TV that locked onto RGB at 12 bits at
//   445.5 MHz, said so in its SCDC, and showed nothing), so it is the user's choice, not a default.
// Each one is written where the driver in use has it; a GPU that sends RGB at more than 8 bits over
// its link is touched by neither (NVKMS's choice is not RGB at 8 bits there).
//
// Where the display does not lock onto what went out (its SCDC, read a moment after the mode set:
// the clock or a channel not locked, or the setup of a scrambled link lost), that mode steps down a
// level for the rest of the session (RGB at 12 bits to YCbCr 4:2:2, YCbCr 4:2:2 to RGB at 8 bits,
// as without the setting), the log says so, and the output is set again at once. A display that
// locks and still shows nothing cannot be told from the source: that is why RGB at 12 bits is not
// on by default.
//
// The decisions are pure: a test runs them on the host.

#include "utils/log.h"

#include <array>
#include <cstdint>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>

#include <unistd.h>

namespace KODI::WINDOWING::GBM::HDR_MORE_BITS
{
inline constexpr const char* YCBCR422_PARAMETER =
    "/sys/module/nvidia_modeset/parameters/hades_hdr_ycbcr422";
inline constexpr const char* RGB12_PARAMETER =
    "/sys/module/nvidia_modeset/parameters/hades_turing_12bpc";

//! What Hades may ask of the driver for HDR in a mode, from the least to the most
enum class Level
{
  RGB8 = 0, //!< nothing: as NVIDIA's driver does it
  YCBCR422 = 1, //!< YCbCr 4:2:2 where RGB would stay at 8 bits
  DEEP = 2, //!< ... and RGB at 12 bits first where it fits (GeForce GTX 16, RTX 20)
};

//! The level of the settings
constexpr Level Wanted(bool moreBits, bool deepColour)
{
  if (!moreBits)
    return Level::RGB8;
  return deepColour ? Level::DEEP : Level::YCBCR422;
}

//! The level for a mode: the settings', below the one that the display did not lock onto in this
//! mode earlier in the session (cap: the most that is left for it)
constexpr Level Allowed(Level wanted, std::optional<Level> cap)
{
  return cap && *cap < wanted ? *cap : wanted;
}

//! The parameters of nvidia-modeset for a level
struct Params
{
  bool ycbcr422 = false;
  bool rgb12 = false;
};
constexpr Params ParamsOf(Level level)
{
  return {level != Level::RGB8, level == Level::DEEP};
}

//! What went out that the parameters made (NV_OUTPUT_LINK, bits 16-23: 0 RGB, 2 YCbCr 4:2:2; and
//! NV_OUTPUT_BPC)
enum class Made
{
  NOTHING, //!< NVKMS's own choice (RGB at 8 bits, or at 10 where the link carries it, or FRL)
  YCBCR422, //!< YCbCr 4:2:2 (NVKMS does not choose it itself for HDR with the format left to it)
  RGB_DEEP, //!< RGB at 12 bits, asked for (NVKMS's own top is 10 unless max_output_color_depth=12)
};

constexpr Made MadeOf(Level asked, std::optional<unsigned int> format, unsigned int bpc)
{
  if (!format)
    return Made::NOTHING;
  if (*format == 2 && asked != Level::RGB8)
    return Made::YCBCR422;
  if (*format == 0 && bpc == 12 && asked == Level::DEEP)
    return Made::RGB_DEEP;
  return Made::NOTHING;
}

//! The level that is left for a mode where the display did not lock onto what was made
constexpr Level Below(Made made)
{
  return made == Made::RGB_DEEP ? Level::YCBCR422 : Level::RGB8;
}

//! What the display's SCDC says of the link (HDMI 2.0: Status_Flags_0, 0x40: bit 0 Clock_Detected,
//! bits 1 to 3 Ch0 to Ch2_Locked; TMDS_Config, 0x20: Scrambling_Enable and TMDS_Bit_Clock_Ratio,
//! which a scrambled link has both of)
enum class Lock
{
  UNKNOWN, //!< not read, or nothing that tells
  LOCKED, //!< the clock detected and the three channels locked (and the scrambling set up)
  NOT_LOCKED, //!< the clock detected and a channel not locked, or a scrambled link's setup lost
};

constexpr Lock LockOf(std::optional<uint8_t> flags, std::optional<uint8_t> config, bool scrambled)
{
  if (scrambled && config && (*config & 0x03) != 0x03)
    return Lock::NOT_LOCKED;
  if (!flags)
    return Lock::UNKNOWN;
  if ((*flags & 0x01) == 0)
    // (no clock detected: a link that carries nothing, or a display that does not fill the flags
    // in below 340 MHz; a scrambled link has them filled in, HDMI 2.0)
    return scrambled ? Lock::NOT_LOCKED : Lock::UNKNOWN;
  if ((*flags & 0x0e) != 0x0e)
    return Lock::NOT_LOCKED;
  return Lock::LOCKED;
}

//! How long after the commit that put it out the display's SCDC is read: the display has had time
//! to lock and to change its picture mode (as CDVMenusKeep waits before its question)
inline constexpr int64_t CHECK_AFTER_MS = 2500;

enum class Step
{
  WAIT, //!< nothing yet
  READ, //!< read the display's SCDC now (on a thread of its own)
  DROP, //!< nothing to look at any more (the output went off, native Dolby Vision took it)
  KEEP, //!< the display locked onto it
  UNKNOWN, //!< what it locked onto cannot be told
  STEP_DOWN, //!< the display did not lock onto it: one level less for this mode, and set it again
};

struct Check
{
  Made made = Made::NOTHING; //!< what went out, made by the parameters (nothing: not armed)
  int64_t sinceMs = 0; //!< since the commit that put it out
  bool outputOn = true; //!< the output is on, and no native Dolby Vision has it
  bool readInFlight = false; //!< a read of the SCDC (this or another) has not answered yet
  std::optional<Lock> lock; //!< what the read for this check found, once it answered
};

constexpr Step Next(const Check& c)
{
  if (c.made == Made::NOTHING)
    return Step::WAIT;
  if (!c.outputOn)
    return Step::DROP;
  if (c.lock)
  {
    switch (*c.lock)
    {
      case Lock::LOCKED:
        return Step::KEEP;
      case Lock::NOT_LOCKED:
        return Step::STEP_DOWN;
      case Lock::UNKNOWN:
        break;
    }
    return Step::UNKNOWN;
  }
  if (c.readInFlight || c.sinceMs < CHECK_AFTER_MS)
    return Step::WAIT;
  return Step::READ;
}

//! For the log
constexpr std::string_view Name(Made made)
{
  switch (made)
  {
    case Made::YCBCR422:
      return "YCbCr 4:2:2";
    case Made::RGB_DEEP:
      return "RGB at 12 bits";
    case Made::NOTHING:
      break;
  }
  return "the driver's own format";
}
constexpr std::string_view Name(Level level)
{
  switch (level)
  {
    case Level::YCBCR422:
      return "YCbCr 4:2:2 where RGB would stay at 8 bits";
    case Level::DEEP:
      return "RGB at 12 bits where it fits, YCbCr 4:2:2 where RGB would stay at 8 bits";
    case Level::RGB8:
      break;
  }
  return "RGB at 8 bits, as without the setting";
}

//! Whether the driver in use has one of the parameters, writable (the setting is shown)
inline bool Supported()
{
  return access(YCBCR422_PARAMETER, W_OK) == 0 || access(RGB12_PARAMETER, W_OK) == 0;
}

//! Whether it has the one of RGB at 12 bits (driver 620: the second setting is shown)
inline bool DeepColourSupported()
{
  return access(RGB12_PARAMETER, W_OK) == 0;
}

//! Each parameter that the driver has is written as asked, where it is not so already. why: for the
//! log, what limits the level (empty: the settings alone)
inline void Apply(const Params& params, std::string_view why = {})
{
  const std::array<std::pair<const char*, bool>, 2> parameters{
      std::pair<const char*, bool>{YCBCR422_PARAMETER, params.ycbcr422},
      std::pair<const char*, bool>{RGB12_PARAMETER, params.rgb12}};
  for (const auto& [path, on] : parameters)
  {
    if (access(path, W_OK) != 0)
      continue;
    const std::string want{on ? "Y" : "N"};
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
      CLog::Log(LOGINFO, "HDR output: {} set to {} (videoscreen.hadeshdrmorebits{}){}", path, want,
                path == std::string_view(RGB12_PARAMETER) ? ", videoscreen.hadeshdrdeepcolour"
                                                          : "",
                why.empty() ? std::string() : std::string(": ") + std::string(why));
  }
}
} // namespace KODI::WINDOWING::GBM::HDR_MORE_BITS

