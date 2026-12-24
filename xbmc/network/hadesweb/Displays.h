/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Phones.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

/*!
 * \file
 * \brief Hades: the outputs of the graphics cards and what is connected to each one, as the kernel says it in
 *        /sys/class/drm: it is read without asking the card for anything, so it does not touch the picture
 */
namespace HADESWEB
{

struct Display
{
  std::string output; //!< "HDMI-A-1"
  std::string name; //!< of the EDID; empty: it does not say one
  bool connected{false};
  bool used{false}; //!< a signal is made for it
  bool sleeps{false}; //!< ... and the output is off, as when the screen is put to sleep
};

//! The name that an EDID gives (the descriptor 0xFC of its first block, VESA E-EDID 3.10.3.4); empty: none
inline std::string NameOfEdid(std::string_view edid)
{
  if (edid.size() < 128 || !edid.starts_with(std::string_view("\x00\xff\xff\xff\xff\xff\xff\x00", 8)))
    return {};
  for (size_t at = 54; at + 18 <= 126; at += 18)
  {
    const std::string_view one = edid.substr(at, 18);
    if (one.substr(0, 5) != std::string_view("\x00\x00\x00\xfc\x00", 5))
      continue;
    std::string name(one.substr(5, one.substr(5).find('\n')));
    // (what a display says of itself is not known to be letters)
    std::ranges::replace_if(name, [](char c) { return c < 0x20 || c > 0x7e; }, ' ');
    return CleanName(name);
  }
  return {};
}

inline std::vector<Display> Displays(const std::string& folder = "/sys/class/drm")
{
  namespace fs = std::filesystem;
  const auto text = [](const fs::path& path)
  {
    std::ifstream file(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), {});
  };
  std::vector<Display> all;
  std::error_code error;
  for (const auto& one : fs::directory_iterator(folder, error))
  {
    // ("card0-HDMI-A-1": the output comes after the card)
    const std::string file = one.path().filename().string();
    const size_t dash = file.find('-');
    if (!file.starts_with("card") || dash == std::string::npos || file.find("Writeback") != std::string::npos)
      continue;
    Display display;
    display.output = file.substr(dash + 1);
    display.connected = text(one.path() / "status").starts_with("connected");
    display.used = text(one.path() / "enabled").starts_with("enabled");
    display.sleeps = display.used && !text(one.path() / "dpms").starts_with("On");
    if (display.connected)
      display.name = NameOfEdid(text(one.path() / "edid"));
    all.push_back(std::move(display));
  }
  std::ranges::sort(all, {}, &Display::output);
  return all;
}

} // namespace HADESWEB
