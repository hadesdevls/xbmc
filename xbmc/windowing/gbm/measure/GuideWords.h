/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Guide.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/*!
 * \file
 * \brief Hades: what the guide (Guide.h) says at each of its steps, and what can be chosen there: the same for the window
 *        of the TV and for the page of a phone, which only draw it.
 *
 * Pure logic: a host test runs it, with the texts of the build.
 */
namespace KODI::WINDOWING::GBM::MEASURE
{

struct Choice
{
  Pressed does;
  std::string label;
  std::string note;
  bool can = true; //!< false: it is there, and its note says why it cannot be chosen
  bool is = false; //!< it is the one that is on, or that was chosen before
  std::string value{}; //!< what it is set to
};

//! A number that was measured: as it was, and as it is with the correction (empty: there is none)
struct Reached
{
  std::string name;
  std::string before;
  std::string after;
};

struct Sheet
{
  enum class Look
  {
    CARD, //!< in the middle of the screen
    SIDE, //!< at the left of the window of a colour, which is not covered
    BELOW, //!< under it
    NOTHING, //!< nothing is over the video
  };
  unsigned int screen = 0; //!< State::screen, for what is pressed
  Look look = Look::CARD;
  std::string title;
  std::string text;
  std::string note;
  std::vector<Reached> numbers;
  std::vector<Choice> choices; //!< the first that can be chosen is the main one, but for what `first` says
  size_t first = 0; //!< the one that has the focus
  int part = -1; //!< percent of what is being done; -1: not known
};

using Words = std::function<std::string(unsigned int id)>;

//! \param mark what the language of the interface has before the decimals of a number
Sheet SheetOf(const State& state, const Words& words, char mark = '.');

//! What a choice goes by on the way to a page and back: "pick.3" (HADESWEB::IsName())
std::string NameOf(const Pressed& pressed);
//! The choice of a sheet with that name (and that file, Press::FILE), if it is there and can be chosen
std::optional<Pressed> PressedOn(const Sheet& sheet, std::string_view name, std::string_view text);

//! The models that work, for who has none
std::string Models();

} // namespace KODI::WINDOWING::GBM::MEASURE
