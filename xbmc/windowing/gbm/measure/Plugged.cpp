/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Plugged.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <system_error>

namespace KODI::WINDOWING::GBM::MEASURE
{
namespace
{

struct Model
{
  std::string_view id; //!< idVendor:idProduct
  std::string_view name;
};

// Those of hades-meter (LibreELEC's packages/mediacenter/hades-meter, meters.c)
constexpr std::array<Model, 9> MODELS{{
    {"0765:5020", "i1Display, ColorChecker Display, ColorMunki Display"},
    {"085c:0300", "Spyder3"},
    {"085c:0400", "Spyder4"},
    {"085c:0500", "Spyder5"},
    {"085c:0a00", "SpyderX"},
    {"085c:0a0a", "SpyderX2"},
    {"085c:0a0b", "Spyder, SpyderPro (2024)"},
    {"273f:1001", "ColorHug"},
    {"273f:1004", "ColorHug2"},
}};

//! The four digits of one of its files; empty: there is none
std::string Id(const std::filesystem::path& file)
{
  std::ifstream in(file);
  std::array<char, 5> text{};
  in.read(text.data(), 4);
  return in.gcount() == 4 ? std::string(text.data(), 4) : std::string{};
}

} // namespace

MetersInUsb MetersPlugged(const std::string& folder)
{
  MetersInUsb found;
  std::error_code error;
  for (std::filesystem::directory_iterator one(folder, error), end; !error && one != end; one.increment(error))
  {
    const std::string id = Id(one->path() / "idVendor") + ':' + Id(one->path() / "idProduct");
    if (const auto model = std::ranges::find(MODELS, id, &Model::id); model != MODELS.end())
      found.emplace(one->path().filename().string(), model->name);
  }
  return found;
}

std::vector<std::string> NewOnes(const MetersInUsb& before, const MetersInUsb& now)
{
  std::vector<std::string> names;
  for (const auto& [place, name] : now)
    if (const auto was = before.find(place); was == before.end() || was->second != name)
      names.push_back(name);
  return names;
}

} // namespace KODI::WINDOWING::GBM::MEASURE
