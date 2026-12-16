/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PlayList.h"

#include "AddonUtils.h"
#include "FileItemList.h"
#include "PlayListPlayer.h"
#include "ServiceBroker.h"
#include "playlists/PlayListFactory.h"
#include "playlists/PlayListFileItemClassify.h"
#include "utils/URIUtils.h"

#include <limits>
#include <vector>

using namespace KODI;

namespace XBMCAddon
{
  namespace xbmc
  {
    //! @todo need a means to check for a valid construction
    //!  either by throwing an exception or by an "isValid" check
    PlayList::PlayList(int playList) :
      iPlayList(playList), pPlayList(NULL)
    {
      // we do not create our own playlist, just using the ones from playlistplayer
      if (PLAYLIST::Id{iPlayList} != PLAYLIST::Id::TYPE_MUSIC &&
          PLAYLIST::Id{iPlayList} != PLAYLIST::Id::TYPE_VIDEO)
        throw PlayListException("PlayList does not exist");

      pPlayList = &CServiceBroker::GetPlaylistPlayer().GetPlaylist(PLAYLIST::Id{playList});
      iPlayList = playList;
    }

    PlayList::~PlayList() = default;

    void PlayList::add(const String& url, XBMCAddon::xbmcgui::ListItem* listitem, int index)
    {
      // a change waits for the main thread to let add-ons in, as it reads the playlist in more
      // than one step (an index, then the item) while it plays it
      XBMCAddonUtils::GuiLock lock(languageHook, false);
      CFileItemList items;

      if (listitem != NULL)
      {
        // an optional listitem was passed
        // set m_strPath to the passed url
        listitem->item->SetPath(url);

        items.Add(listitem->item);
      }
      else
      {
        CFileItemPtr item(new CFileItem(url, false));
        item->SetLabel(url);

        items.Add(item);
      }

      pPlayList->Insert(items, index);
    }

    bool PlayList::load(const char* cFileName)
    {
      CFileItem item(cFileName);
      item.SetPath(cFileName);

      if (PLAYLIST::IsPlayList(item))
      {
        // load playlist and copy al items to existing playlist

        // load a playlist like .m3u, .pls
        // first get correct factory to load playlist
        std::unique_ptr<PLAYLIST::CPlayList> pPlayList(PLAYLIST::CPlayListFactory::Create(item));
        if (nullptr != pPlayList)
        {
          // load it
          if (!pPlayList->Load(item.GetPath()))
            //hmmm unable to load playlist?
            return false;

          // the file is read before, as it can wait for the network
          XBMCAddonUtils::GuiLock lock(languageHook, false);

          // clear current playlist
          CServiceBroker::GetPlaylistPlayer().ClearPlaylist(PLAYLIST::Id{this->iPlayList});

          // add each item of the playlist to the playlistplayer
          for (int i=0; i < pPlayList->size(); ++i)
          {
            CFileItemPtr playListItem =(*pPlayList)[i];
            if (playListItem->GetLabel().empty())
              playListItem->SetLabel(URIUtils::GetFileName(playListItem->GetPath()));

            this->pPlayList->Add(playListItem);
          }
        }
      }
      else
        // filename is not a valid playlist
        throw PlayListException("Not a valid playlist");

      return true;
    }

    void PlayList::remove(const char* filename)
    {
      XBMCAddonUtils::GuiLock lock(languageHook, false);
      pPlayList->Remove(filename);
    }

    void PlayList::clear()
    {
      XBMCAddonUtils::GuiLock lock(languageHook, false);
      pPlayList->Clear();
    }

    int PlayList::size()
    {
      return pPlayList->size();
    }

    void PlayList::shuffle()
    {
      XBMCAddonUtils::GuiLock lock(languageHook, false);
      pPlayList->Shuffle();
    }

    void PlayList::unshuffle()
    {
      XBMCAddonUtils::GuiLock lock(languageHook, false);
      pPlayList->UnShuffle();
    }

    int PlayList::getposition()
    {
      return CServiceBroker::GetPlaylistPlayer().GetCurrentItemIdx();
    }

    XBMCAddon::xbmcgui::ListItem* PlayList::operator [](long i)
    {
      // in one step: the main thread can change the playlist after its size is read
      CFileItemPtr ptr;
      if (i >= 0)
      {
        if (i <= std::numeric_limits<int>::max())
          ptr = pPlayList->Get(static_cast<int>(i));
      }
      else
      {
        const std::vector<CFileItemPtr> items = pPlayList->GetItems();
        const long pos = i + static_cast<long>(items.size());
        if (pos >= 0)
          ptr = items[pos];
      }

      if (!ptr)
        throw PlayListException("array out of bound");

      return new XBMCAddon::xbmcgui::ListItem(ptr);
    }
  }
}

