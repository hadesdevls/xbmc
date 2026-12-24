/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cerrno>
#include <charconv>
#include <string>
#include <string_view>

#include <fcntl.h>
#include <unistd.h>

/*!
 * \brief Hades: the bits per color component that amdgpu, i915 and xe send now, for the player
 *        information
 *
 * "max bpc" of the connector is only a limit: the driver takes the most that the display, the mode
 * and the link carry up to it. What it took is in the state of the CRTC, and both display codes say
 * it in debugfs, for SDR as for HDR, also for a mode that another program left:
 * crtc-<index>/amdgpu_current_bpc (stream->timing.display_color_depth) and
 * crtc-<index>/i915_current_bpc (pipe_bpp / 3; xe uses the display code of i915). It is the state
 * that the last commit left, not the answer to a TEST_ONLY question (DVBRIDGE_LINK_FORMAT, which
 * i915 and amdgpu give for HDR alone, with its format).
 *
 * With the kernel locked down, debugfs opens only files that nobody can write
 * (debugfs_locked_down()): that of i915 is one, and that of amdgpu with linux-9904 of Hades. Where
 * it cannot be read, nothing is known, and the page says the limit, as before.
 *
 * It is what is read where the kernel does not say the whole of what it sends (OutputSaid.h).
 *
 * The kernel takes the lock of the CRTC for the answer, and amdgpu that of the mode configuration
 * too, which is held while the EDID of a display is read: so it is never read on the thread that
 * draws (OUTPUT_SAID::CReader).
 */
namespace KODI::WINDOWING::GBM::LINK_BPC
{
//! The file of the CRTC of that index on that DRM device; empty for a driver that has none
inline std::string FileOf(std::string_view driver,
                          unsigned int minor,
                          unsigned int crtc,
                          const std::string& root = "/sys/kernel/debug")
{
  const char* const name = driver == "amdgpu"                      ? "amdgpu_current_bpc"
                           : driver == "i915" || driver == "xe" ? "i915_current_bpc"
                                                                 : nullptr;
  if (!name)
    return {};
  return root + "/dri/" + std::to_string(minor) + "/crtc-" + std::to_string(crtc) + "/" + name;
}

//! Whether it is one of the depths of a link
inline bool IsDepth(unsigned int bpc)
{
  return bpc == 6 || bpc == 8 || bpc == 10 || bpc == 12 || bpc == 16;
}

//! "Current: 8" and the end of its line: the depth; 0 for anything else, and for a number that is
//! none of the depths of a link (6, 8, 10, 12, 16: a CRTC that is off says 0)
inline unsigned int Parse(std::string_view text)
{
  constexpr std::string_view LABEL{"Current: "};
  if (text.substr(0, LABEL.size()) != LABEL)
    return 0;
  text.remove_prefix(LABEL.size());
  unsigned int bpc = 0;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), bpc);
  if (error != std::errc{} || (end != text.data() + text.size() && *end != '\n'))
    return 0;
  return IsDepth(bpc) ? bpc : 0;
}

//! What the file says now; 0 where it cannot be read
inline unsigned int Read(const std::string& file)
{
  const int fd = open(file.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return 0;
  char text[64];
  ssize_t length;
  do
    length = ::read(fd, text, sizeof(text));
  while (length < 0 && errno == EINTR);
  ::close(fd);
  return length > 0 ? Parse({text, static_cast<size_t>(length)}) : 0;
}
} // namespace KODI::WINDOWING::GBM::LINK_BPC
