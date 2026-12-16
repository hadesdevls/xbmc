/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/FilmMemory.h"

#include <memory>
#include <optional>
#include <string>

class CEvent;
class CFileItem;
struct SelectionStream;

/*!
 * \brief Hades: what VideoPlayer gives the settings kept for films (FilmMemory.h): the identity of the
 *        item that plays and the facts of its streams
 */
namespace KODI::FILMMEMORY
{

/*!
 * \brief The identity of an item whose settings are kept by it, not by its path: with
 *        "Remember the settings of films from add-ons" (videoplayer.hadesfilmmemory) on, a film or
 *        an episode with ids of its own (IdentityOf()), not of the library (an item of the library
 *        keeps its settings by its file, as in Kodi), that an add-on plays (its path is an add-on's,
 *        or what plays is a stream from the internet). Files of this device and of the local
 *        network keep theirs by their path, as in Kodi.
 * \param[out] why, where nothing is given and it was looked at, for the log (empty otherwise)
 */
std::optional<Identity> IdentityOfItem(const CFileItem& item, std::string& why);

//! The key that the output chosen for a video (DVOutputMemory.h) is kept by, for an item with an
//! identity: the same for each source of the film or episode
std::string OutputMemoryKey(const Identity& identity);

Track TrackOf(const SelectionStream& stream);
Picture PictureOf(const SelectionStream& stream);

//! What the player knows of the film that plays
struct FilmState
{
  std::optional<Identity> identity;
  Release release;
  //! set when the settings kept for the path were given to the player (RequestVideoSettings())
  std::shared_ptr<CEvent> settingsLoaded;
  bool looked{false}; //!< the records were looked at for this file
  bool restored{false}; //!< a record was found for it
  bool subtitleChosen{false}; //!< a choice of subtitles was taken again
  bool subtitleVisibleAtStart{false};
};

} // namespace KODI::FILMMEMORY
