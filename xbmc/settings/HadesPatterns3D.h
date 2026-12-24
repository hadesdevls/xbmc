/*
 *  Copyright (C) 2026 Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <array>
#include <cstdint>
#include <string_view>

/*!
 * \brief The test patterns of 3D (the package hades-patterns, cards_3d() of its gen_patterns.py): a
 *        picture of its own for each eye, a card a chapter, in three files with the ways that 3D
 *        films come in. What each card must look like is said in the list where it is chosen
 *        (ShowHadesPatterns()) and for a moment when it comes up (CVideoPlayer::UpdatePlayState()).
 */
namespace KODI::PATTERNS3D
{
struct File
{
  const char* file;
  uint32_t label;
  uint32_t description;
};

inline constexpr std::array FILES{
    File{"hades-patterns-3d-full.mkv", 66967, 66968},
    File{"hades-patterns-3d-sbs.mkv", 66969, 66970},
    File{"hades-patterns-3d-tab.mkv", 66971, 66972},
};

struct Card
{
  uint32_t name;
  uint32_t what; //!< what must be seen
};

//! The cards, in the order of the chapters of each file
inline constexpr std::array CARDS{
    Card{66973, 66974}, // which eye
    Card{66975, 66976}, // crosstalk, by colour
    Card{66977, 66978}, // crosstalk, measured
    Card{66979, 66980}, // resolution
    Card{66981, 66982}, // depth
    Card{66983, 66984}, // black
    Card{66985, 66986}, // white
    Card{66987, 66988}, // greys
};

//! How long a card is shown before the next one, in ms (HOLD_MS of gen_patterns.py)
inline constexpr int64_t HOLD_MS = 3600 * 1000;

//! \return whether that file is one of them
constexpr bool IsOne(std::string_view path)
{
  const std::string_view name = path.substr(path.rfind('/') + 1);
  for (const File& f : FILES)
    if (name == f.file)
      return true;
  return false;
}

//! \return the card of a chapter (from 1 on); nullptr where there is none
constexpr const Card* CardOf(int chapter)
{
  return chapter >= 1 && chapter <= static_cast<int>(CARDS.size()) ? &CARDS[chapter - 1] : nullptr;
}
} // namespace KODI::PATTERNS3D
