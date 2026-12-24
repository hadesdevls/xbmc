/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <array>
#include <string_view>

/*!
 * \file
 * \brief Hades: the settings that a phone may read and change ("Hades in your browser"): whole categories of
 *        system/settings/settings.xml, so a new setting in one of them is there by itself, and what is left out of
 *        them by what it is. The network, the system, the add-ons, the files and the passwords are not in any: they
 *        cannot be asked about either.
 *
 * tools/regress/hades-web (LibreELEC Hades) reads settings.xml with this: a setting of Hades that is in no category
 * of the list, or that is left out of one, fails there unless it is said why.
 */
namespace HADESWEB
{

//! The categories, as "section.category" of settings.xml, in the order in which the page has them
inline constexpr std::array CATEGORIES{
    std::string_view{"player.videoplayer"}, std::string_view{"system.dolbyvision"},
    std::string_view{"system.hdr"},         std::string_view{"system.display"},
    std::string_view{"system.projector"},   std::string_view{"system.picturecalibration"},
    std::string_view{"system.audio"},       std::string_view{"player.language"},
    std::string_view{"player.subtitles"},
};

//! Those that change what goes out to the screen: one that it does not take leaves it black, so each one goes back by
//! itself unless somebody says that the picture looks well
inline constexpr std::array MAY_GO_BLACK{
    std::string_view{"videoscreen.monitor"},
    std::string_view{"videoscreen.screen"},
    std::string_view{"videoscreen.resolution"},
    std::string_view{"videoscreen.screenmode"},
    std::string_view{"videoscreen.whitelist"},
    std::string_view{"videoscreen.hadestry48hz"},
    std::string_view{"videoscreen.hadeshdmivrr"},
    std::string_view{"videoscreen.hadesvrrvideomode"},
    std::string_view{"videoscreen.hadesamdhdr10plusvrr"},
    std::string_view{"videoscreen.10bitsurfaces"},
    std::string_view{"videoscreen.stereoscopicmode"},
    std::string_view{"videoscreen.hades3doutput"},
    std::string_view{"videoscreen.hades3dcolour"},
    std::string_view{"videoscreen.hadesdvnative"},
    std::string_view{"videoscreen.hadesdvmenus"},
    std::string_view{"videoscreen.hadesdvsdrvideo"},
    std::string_view{"videoscreen.hadesdvlowlatency"},
    std::string_view{"videoscreen.hadesdvllalways"},
    std::string_view{"videoscreen.hadesdvhdmi14b"},
    std::string_view{"videoscreen.hadesdvconverter"},
    std::string_view{"videoscreen.hadesdvdce"},
    std::string_view{"videoscreen.hadesdvtransport"},
    std::string_view{"videoscreen.hadesdvavibt2020"},
    std::string_view{"winsystem.ishdrdisplay"},
    std::string_view{"videoscreen.hadeshdr10menus"},
    std::string_view{"videoscreen.hadessdrashdr10"},
    std::string_view{"videoscreen.hadeshdr10tunnel"},
    std::string_view{"videoscreen.hadeshdr10tunnelall"},
    std::string_view{"videoscreen.hadeshdrrgb12"},
    std::string_view{"videoscreen.hadeshdr420"},
    std::string_view{"videoscreen.hadescolorformat"},
    std::string_view{"videoscreen.hadesmaxbpc"},
    std::string_view{"videoscreen.hadespassivedeep"},
    std::string_view{"videoscreen.hadesfloatoutput"},
    std::string_view{"videoscreen.hadeshdrdepth"},
    std::string_view{"videoscreen.hadeshdrmorebits"},
    std::string_view{"videoscreen.hadeshdrdeepcolour"},
    std::string_view{"videoscreen.hadesaviunderscan"},
    std::string_view{"videoscreen.hadeshdrgmp"},
};

//! Those that Kodi tries with the display as soon as they are turned on, with a question on the TV before and another
//! after (CWinSystemBase::TriedSettingChanged()): it takes somebody in front of it, and off again is what they are until
//! the yes. So nothing else asks about them, and a Moment that starts by itself does not have them
inline constexpr std::array TRIED_AT_THE_TV{
    std::string_view{"videoscreen.hadesdv1080"},
    std::string_view{"videoscreen.hadesdvprofile20"},
    std::string_view{"videoscreen.hadesdvtrydisplay"},
    std::string_view{"videoscreen.hadeshdr10plusdp"},
};

//! What a setting has to be to be offered, as settings.xml says it: its type, its control, its level (4: of Kodi
//! alone) and the text that names it
struct About
{
  std::string_view type; //!< "boolean", "integer", "number", "string", "list[...]", "path", "addon", "action"
  std::string_view control; //!< "toggle", "spinner", "list", "slider", "edit", "button", "colorbutton"
  int level{0};
  int label{0};
};

inline bool IsCategory(std::string_view category)
{
  return std::ranges::find(CATEGORIES, category) != CATEGORIES.end();
}

inline bool MayGoBlack(std::string_view id)
{
  return std::ranges::find(MAY_GO_BLACK, id) != MAY_GO_BLACK.end();
}

inline bool TriedAtTheTv(std::string_view id)
{
  return std::ranges::find(TRIED_AT_THE_TV, id) != TRIED_AT_THE_TV.end();
}

//! Whether a setting of one of those categories is offered. What is written with a keyboard is not (an address, a
//! password, a file), nor what opens something on the TV: only what has its own values to choose from
inline bool IsOffered(const About& about)
{
  if (about.level < 0 || about.level > 3 || about.label <= 0)
    return false;
  const bool chosen = about.control == "spinner" || about.control == "list";
  if (about.type == "boolean")
    return about.control == "toggle";
  if (about.type == "integer" || about.type == "number")
    return chosen || about.control == "slider";
  if (about.type == "string")
    return chosen || about.control == "colorbutton";
  if (about.type == "list[integer]" || about.type == "list[string]")
    return about.control == "list";
  return false;
}

} // namespace HADESWEB
