/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace KODI::HOME
{
//! \brief What a folder of an add-on lists, as far as the add-on says it.
enum class Content : uint8_t
{
  NOTHING,
  UNKNOWN, //!< titles, and not a word of what they are
  MOVIES,
  TVSHOWS,
  EPISODES,
  MIXED, //!< films and series
  FOLDERS //!< no titles: folders to go into, such as genres
};

//! \brief How a row shows it.
enum class Look : uint8_t
{
  POSTER,
  LANDSCAPE,
  TILES //!< a small button with the name of each folder
};

//! \brief What is looked at in an entry of a folder. It is all public: any skin can see it.
struct Entry
{
  bool folder{false}; //!< it opens a list
  bool plays{false}; //!< it says that it can be played
  std::string type; //!< the media type: movie, tvshow, episode... or empty
  bool told{false}; //!< it has a year, a plot, a duration
  bool poster{false};
  bool apart{false}; //!< the add-on keeps it on top or at the end, whatever the order
};

struct Catalogue
{
  Content content{Content::NOTHING};
  Look look{Look::POSTER};
  std::vector<size_t> shown; //!< the entries that belong in a row
};

/*!
 \brief Tell the titles of a folder from what is only there to move around in the add-on.

 Add-ons put "Next page", "Search" or "Settings" among the titles. They are of use in the add-on, and in a
 row they would be a card that is no title. A folder of nothing but folders is another thing, and all
 of them are shown. Nothing is decided by a name: they are in the language of the user.
 \param listed the content that the add-on gave to the whole list, or empty
 */
inline Catalogue Judge(std::string_view listed, const std::vector<Entry>& entries)
{
  const auto typeOf = [](const Entry& entry)
  {
    const std::string_view type = entry.type;
    if (type == "movie" || type == "set")
      return Content::MOVIES;
    if (type == "tvshow" || type == "season")
      return Content::TVSHOWS;
    if (type == "episode")
      return Content::EPISODES;
    return type == "video" || type == "musicvideo" ? Content::UNKNOWN : Content::NOTHING;
  };

  size_t typed = 0;
  size_t looks = 0;
  for (const auto& entry : entries)
    if (!entry.apart)
    {
      typed += typeOf(entry) != Content::NOTHING ? 1 : 0;
      looks += entry.plays || entry.told || entry.poster ? 1 : 0;
    }

  // Where the add-on says what its titles are, what says nothing is not one of them.
  const auto isTitle = [&](const Entry& entry)
  {
    if (entry.apart)
      return false;
    if (typeOf(entry) != Content::NOTHING)
      return true;
    return typed * 2 <= looks && (entry.plays || entry.told || entry.poster);
  };

  Catalogue catalogue;
  std::vector<size_t> folders;
  size_t movies = 0;
  size_t shows = 0;
  size_t episodes = 0;
  size_t posters = 0;
  for (size_t i = 0; i < entries.size(); ++i)
  {
    const auto& entry = entries[i];
    if (!isTitle(entry))
    {
      if (entry.folder && !entry.apart)
        folders.push_back(i);
      continue;
    }
    catalogue.shown.push_back(i);
    movies += typeOf(entry) == Content::MOVIES ? 1 : 0;
    shows += typeOf(entry) == Content::TVSHOWS ? 1 : 0;
    episodes += typeOf(entry) == Content::EPISODES ? 1 : 0;
    posters += entry.poster ? 1 : 0;
  }

  const size_t titles = catalogue.shown.size();
  if (titles == 0 || titles < folders.size())
  {
    // A few titles on top of a menu do not make it a list of titles.
    catalogue.shown = std::move(folders);
    catalogue.content = catalogue.shown.empty() ? Content::NOTHING : Content::FOLDERS;
    catalogue.look = Look::TILES;
    return catalogue;
  }

  // One in ten of another kind, such as a short film among the series, does not change what a list is.
  const size_t told = movies + shows + episodes;
  const auto nearly = [told](size_t count) { return told > 0 && count * 10 >= told * 9; };
  if (told == 0)
  {
    catalogue.content = listed == "movies" || listed == "sets"       ? Content::MOVIES
                        : listed == "tvshows" || listed == "seasons" ? Content::TVSHOWS
                        : listed == "episodes"                       ? Content::EPISODES
                                                                     : Content::UNKNOWN;
  }
  else if (nearly(movies))
    catalogue.content = Content::MOVIES;
  else if (nearly(episodes))
    catalogue.content = Content::EPISODES;
  else if (nearly(shows + episodes))
    catalogue.content = Content::TVSHOWS;
  else
    catalogue.content = Content::MIXED;

  // An episode has a still of its own. A film or a series has a poster, whatever the add-on calls it.
  const bool upright = catalogue.content != Content::EPISODES &&
                       (catalogue.content != Content::UNKNOWN || posters * 2 >= titles);
  catalogue.look = upright ? Look::POSTER : Look::LANDSCAPE;
  return catalogue;
}

constexpr std::string_view LookName(Look look)
{
  return look == Look::TILES ? "tiles" : look == Look::LANDSCAPE ? "landscape" : "poster";
}
} // namespace KODI::HOME
