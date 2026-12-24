/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <memory>
#include <string>

class CFileItem;
class CURL;

namespace KODI::PLAYLIST
{
  class CPlayList;

  class CPlayListFactory
  {
  public:
    static CPlayList* Create(const CURL& url);
    static CPlayList* Create(const std::string& filename);
    static CPlayList* Create(const CFileItem& item);
    static bool IsPlaylist(const CURL& url);
    static bool IsPlaylist(const std::string& filename);
    static bool IsPlaylist(const CFileItem& item);

    //! Hades: what CreateAndLoad() made of a playlist file
    enum class LoadResult
    {
      NO_PLAYLIST, //!< Create() made no playlist for it
      LOADED,
      NOT_LOADED, //!< CPlayList::Load() failed
      CANCELLED, //!< the user cancelled the wait for its server
    };

    /*! \brief Hades: Create(item) and CPlayList::Load(path), with the thread of the interface
     going on while a server is asked
     Loading a playlist file reads it, and Create() may ask a stream for its MIME type. For a path
     on a server (CApplicationPlay::AsksAServer()), on the thread of the interface, both run on a
     thread of its own, with a copy of the item, while the thread of the interface waits as
     CGUIDialogBusy::WaitDetached() does (drawing, taking input, the busy dialog after 100 ms, Back
     cancels). Any other path, or on any other thread, is loaded here.
     \param item the playlist file, as for Create(); its MIME type is set as Create() sets it
     \param path the path that is loaded
     \param[out] playlist the playlist Create() made, loaded or not; empty if it made none or the
     wait was cancelled
     */
    static LoadResult CreateAndLoad(CFileItem& item,
                                    const std::string& path,
                                    std::unique_ptr<CPlayList>& playlist);
  };
}
