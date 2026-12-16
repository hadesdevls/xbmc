/*
 *  Copyright (C) 2026-present Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: "underscanned" in the AVI InfoFrame of every picture on NVIDIA graphics
// (videoscreen.hadesaviunderscan, off by default). The AVI InfoFrame tells the display how the
// picture is scanned. NVIDIA's driver says nothing (S1S0 0, "no data"), and a TV whose overscan is
// automatic may then crop about 1 % from each side and scale the rest up; Linux says
// "underscanned" on Intel and AMD. With Dolby Vision nvidia-modeset says it in any case
// (nvidia-open-kernel-modules-9088, nvidia-legacy-open-9102). For SDR, HDR10 and HLG it says it
// where its parameter hades_avi_underscan asks, which this writes a moment after Kodi's start (the
// module starts with it off at each boot) and after each change of the setting. The parameter
// counts from the next mode set of the head, or the next change of its HDR or vendor InfoFrame: where
// the output is on, drives an HDMI display and no Dolby Vision goes out, the output is turned off
// and on so that it goes out now; Dolby Vision says underscanned either way, and its end sends the
// AVI InfoFrame again. Off by default: someone who set Kodi's own overscan for a TV that crops would
// get a black border.
//
// The decision is pure: a test runs it on the host.

#include <fstream>
#include <optional>
#include <string>
#include <string_view>

#include <unistd.h>

namespace KODI::WINDOWING::GBM::AVI_UNDERSCAN
{
inline constexpr const char* PARAMETER = "/sys/module/nvidia_modeset/parameters/hades_avi_underscan";
//! The setting (here, not in Settings.h: only the window system of GBM reads it)
inline constexpr const char* SETTING = "videoscreen.hadesaviunderscan";

//! How long after Kodi's first frame, or the first frame after a change of the setting, the
//! parameter is looked at: the start of the output has settled
inline constexpr int LOOK_AFTER_MS = 1000;

//! The value of a boolean parameter as the kernel prints it ("Y" or "N"); nothing for any other text
constexpr std::optional<bool> ValueOf(std::string_view text)
{
  if (text == "Y")
    return true;
  if (text == "N")
    return false;
  return std::nullopt;
}

enum class Act
{
  NOTHING, //!< the parameter is as the setting wants it, or the driver in use has none
  WRITE, //!< written; it goes out with the next mode set or the next end of Dolby Vision
  WRITE_AND_SET_AGAIN, //!< written, and the output turned off and on so that it goes out now
};

/*!
 * \param parameter the parameter now; nothing where the driver in use has none, or it says another
 *        value
 * \param wanted the setting
 * \param outputOn the output is on (its CRTC active)
 * \param hdmi the card drives the display as HDMI (an HDMI connector, or a DisplayPort one with a
 *        passive dual-mode adaptor): only there is there an AVI InfoFrame to send again
 * \param dolbyVision Dolby Vision goes out (native output, or the menus in Dolby Vision): the AVI
 *        InfoFrame says underscanned already
 */
constexpr Act Decide(std::optional<bool> parameter, bool wanted, bool outputOn, bool hdmi,
                     bool dolbyVision)
{
  if (!parameter || *parameter == wanted)
    return Act::NOTHING;
  if (!outputOn || !hdmi || dolbyVision)
    return Act::WRITE;
  return Act::WRITE_AND_SET_AGAIN;
}

//! Whether the driver in use has the parameter, writable (the setting is shown)
inline bool Supported()
{
  return access(PARAMETER, W_OK) == 0;
}

//! The parameter now: nothing where the driver in use has none
inline std::optional<bool> Read()
{
  if (!Supported())
    return std::nullopt;
  std::ifstream in(PARAMETER);
  std::string text;
  in >> text;
  return ValueOf(text);
}

inline bool Write(bool on)
{
  std::ofstream out(PARAMETER);
  out << (on ? "Y" : "N");
  out.close();
  return static_cast<bool>(out);
}
} // namespace KODI::WINDOWING::GBM::AVI_UNDERSCAN
