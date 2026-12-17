/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PlayList.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "PlayListFactory.h"
#include "ServiceBroker.h"
#include "filesystem/File.h"
#include "interfaces/AnnouncementManager.h"
#include "music/MusicFileItemClassify.h"
#include "music/tags/MusicInfoTag.h"
#include "threads/CriticalSection.h"
#include "utils/Random.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <algorithm>
#include <cassert>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace MUSIC_INFO;
using namespace XFILE;

namespace KODI::PLAYLIST
{

CPlayList::CPlayList(Id id /* = PLAYLIST::TYPE_NONE */) : m_id(id)
{
  m_iPlayableItems = -1;
  m_bShuffled = false;
  m_bWasPlayed = false;
}

CPlayList::CPlayList(const CPlayList& playlist)
{
  std::unique_lock lock(playlist.m_lock);
  m_id = playlist.m_id;
  m_strPlayListName = playlist.m_strPlayListName;
  m_strBasePath = playlist.m_strBasePath;
  m_iPlayableItems = playlist.m_iPlayableItems;
  m_bShuffled = playlist.m_bShuffled;
  m_bWasPlayed = playlist.m_bWasPlayed;
  m_vecItems = playlist.m_vecItems;
}

CPlayList& CPlayList::operator=(const CPlayList& playlist)
{
  if (this == &playlist)
    return *this;

  // one lock at a time: two playlists copied into each other on two threads can't wait for each
  // other
  const CPlayList copy(playlist);
  std::unique_lock lock(m_lock);
  m_id = copy.m_id;
  m_strPlayListName = copy.m_strPlayListName;
  m_strBasePath = copy.m_strBasePath;
  m_iPlayableItems = copy.m_iPlayableItems;
  m_bShuffled = copy.m_bShuffled;
  m_bWasPlayed = copy.m_bWasPlayed;
  m_vecItems = copy.m_vecItems;
  return *this;
}

void CPlayList::AnnounceRemove(int pos)
{
  if (m_id == Id::TYPE_NONE)
    return;

  CVariant data;
  data["playlistid"] = static_cast<int>(m_id);
  data["position"] = pos;
  CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::Playlist, "OnRemove", data);
}

void CPlayList::AnnounceClear()
{
  if (m_id == Id::TYPE_NONE)
    return;

  CVariant data;
  data["playlistid"] = static_cast<int>(m_id);
  CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::Playlist, "OnClear", data);
}

void CPlayList::AnnounceAdd(const std::shared_ptr<CFileItem>& item, int pos)
{
  if (m_id == Id::TYPE_NONE)
    return;

  CVariant data;
  data["playlistid"] = static_cast<int>(m_id);
  data["position"] = pos;
  CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::Playlist, "OnAdd", item, data);
}

void CPlayList::Add(const std::shared_ptr<CFileItem>& item, int iPosition, int iOrder)
{
  std::unique_lock lock(m_lock);
  int iOldSize = size();
  if (iPosition < 0 || iPosition >= iOldSize)
    iPosition = iOldSize;
  if (iOrder < 0 || iOrder >= iOldSize)
    item->SetProgramCount(iOldSize);
  else
    item->SetProgramCount(iOrder);

  // increment the playable counter
  item->ClearProperty("unplayable");
  if (m_iPlayableItems < 0)
    m_iPlayableItems = 1;
  else
    m_iPlayableItems++;

  // set 'IsPlayable' property - needed for properly handling plugin:// URLs
  item->SetProperty("IsPlayable", true);

  // set 'BasePath' property - needed for properly handling browse for subtitles
  if (!item->HasProperty("BasePath"))
    item->SetProperty("BasePath", m_strBasePath);

  //CLog::Log(LOGDEBUG,"{} item:({:02}/{:02})[{}]", __FUNCTION__, iPosition, item->GetProgramCount(), item->GetPath());
  if (iPosition == iOldSize)
    m_vecItems.push_back(item);
  else
  {
    ivecItems it = m_vecItems.begin() + iPosition;
    m_vecItems.insert(it, 1, item);
    // correct any duplicate order values
    if (iOrder < iOldSize)
      IncrementOrder(iPosition + 1, iOrder);
  }
  AnnounceAdd(item, iPosition);
}

void CPlayList::Add(const std::shared_ptr<CFileItem>& item)
{
  Add(item, -1, -1);
}

void CPlayList::Add(const CPlayList& playlist)
{
  // the items of the other playlist are taken before this one is locked
  InsertItems(playlist.GetItems(), -1);
}

void CPlayList::Add(const CFileItemList& items)
{
  Insert(items, -1);
}

void CPlayList::Insert(const CPlayList& playlist, int iPosition /* = -1 */)
{
  InsertItems(playlist.GetItems(), iPosition);
}

void CPlayList::Insert(const CFileItemList& items, int iPosition /* = -1 */)
{
  std::vector<std::shared_ptr<CFileItem>> list;
  list.reserve(items.Size());
  for (int i = 0; i < items.Size(); i++)
    list.emplace_back(items[i]);
  InsertItems(list, iPosition);
}

void CPlayList::InsertItems(const std::vector<std::shared_ptr<CFileItem>>& items, int iPosition)
{
  // all of them in one step, so that no other thread sees a part of them
  std::unique_lock lock(m_lock);

  // out of bounds so just add to the end
  const int iSize = size();
  const bool atEnd = iPosition < 0 || iPosition >= iSize;
  for (size_t i = 0; i < items.size(); i++)
  {
    if (atEnd)
      Add(items[i], -1, -1);
    else
    {
      const int iPos = iPosition + static_cast<int>(i);
      Add(items[i], iPos, iPos);
    }
  }
}

void CPlayList::Insert(const std::shared_ptr<CFileItem>& item, int iPosition /* = -1 */)
{
  std::unique_lock lock(m_lock);

  // out of bounds so just add to the end
  int iSize = size();
  if (iPosition < 0 || iPosition >= iSize)
  {
    Add(item);
    return;
  }
  Add(item, iPosition, iPosition);
}

void CPlayList::DecrementOrder(int iOrder)
{
  if (iOrder < 0) return;

  // it was the last item so do nothing
  if (iOrder == size()) return;

  // fix all items with an order greater than the removed iOrder
  ivecItems it;
  it = m_vecItems.begin();
  while (it != m_vecItems.end())
  {
    CFileItemPtr item = *it;
    const int programCount{item->GetProgramCount()};
    if (programCount > iOrder)
    {
      //CLog::Log(LOGDEBUG,"{} fixing item at order {}", __FUNCTION__, item->GetProgramCount());
      item->SetProgramCount(programCount - 1);
    }
    ++it;
  }
}

void CPlayList::IncrementOrder(int iPosition, int iOrder)
{
  if (iOrder < 0) return;

  // fix all items with an order equal or greater to the added iOrder at iPos
  ivecItems it;
  it = m_vecItems.begin() + iPosition;
  while (it != m_vecItems.end())
  {
    CFileItemPtr item = *it;
    const int programCount{item->GetProgramCount()};
    if (programCount >= iOrder)
    {
      //CLog::Log(LOGDEBUG,"{} fixing item at order {}", __FUNCTION__, item->GetProgramCount());
      item->SetProgramCount(programCount + 1);
    }
    ++it;
  }
}

void CPlayList::Clear()
{
  std::unique_lock lock(m_lock);
  bool announce = false;
  if (!m_vecItems.empty())
  {
    m_vecItems.erase(m_vecItems.begin(), m_vecItems.end());
    announce = true;
  }
  m_strPlayListName = "";
  m_iPlayableItems = -1;
  m_bWasPlayed = false;

  if (announce)
    AnnounceClear();
}

int CPlayList::size() const
{
  std::unique_lock lock(m_lock);
  return (int)m_vecItems.size();
}

const std::shared_ptr<CFileItem> CPlayList::operator[](int iItem) const
{
  std::unique_lock lock(m_lock);
  if (iItem < 0 || iItem >= size())
  {
    assert(false);
    CLog::Log(LOGERROR, "Error trying to retrieve an item that's out of range");
    return CFileItemPtr();
  }
  return m_vecItems[iItem];
}

std::shared_ptr<CFileItem> CPlayList::operator[](int iItem)
{
  std::unique_lock lock(m_lock);
  if (iItem < 0 || iItem >= size())
  {
    assert(false);
    CLog::Log(LOGERROR, "Error trying to retrieve an item that's out of range");
    return CFileItemPtr();
  }
  return m_vecItems[iItem];
}

std::shared_ptr<CFileItem> CPlayList::Get(int position) const
{
  std::unique_lock lock(m_lock);
  if (position < 0 || position >= static_cast<int>(m_vecItems.size()))
    return {};
  return m_vecItems[position];
}

std::vector<std::shared_ptr<CFileItem>> CPlayList::GetItems() const
{
  std::unique_lock lock(m_lock);
  return m_vecItems;
}

void CPlayList::Shuffle(int iPosition)
{
  std::unique_lock lock(m_lock);
  if (size() == 0)
    // nothing to shuffle, just set the flag for later
    m_bShuffled = true;
  else
  {
    if (iPosition >= size())
      return;
    if (iPosition < 0)
      iPosition = 0;
    CLog::Log(LOGDEBUG, "{} shuffling at pos:{}", __FUNCTION__, iPosition);

    ivecItems it = m_vecItems.begin() + iPosition;
    KODI::UTILS::RandomShuffle(it, m_vecItems.end());

    // the list is now shuffled!
    m_bShuffled = true;
  }
}

struct SSortPlayListItem
{
  static bool PlaylistSort(const CFileItemPtr &left, const CFileItemPtr &right)
  {
    return (left->GetProgramCount() < right->GetProgramCount());
  }
};

void CPlayList::UnShuffle()
{
  std::unique_lock lock(m_lock);
  std::sort(m_vecItems.begin(), m_vecItems.end(), SSortPlayListItem::PlaylistSort);
  // the list is now unshuffled!
  m_bShuffled = false;
}

bool CPlayList::IsShuffled() const
{
  std::unique_lock lock(m_lock);
  return m_bShuffled;
}

void CPlayList::SetPlayed(bool bPlayed)
{
  std::unique_lock lock(m_lock);
  m_bWasPlayed = true;
}

bool CPlayList::WasPlayed() const
{
  std::unique_lock lock(m_lock);
  return m_bWasPlayed;
}

int CPlayList::GetPlayable() const
{
  std::unique_lock lock(m_lock);
  return m_iPlayableItems;
}

std::string CPlayList::GetName() const
{
  std::unique_lock lock(m_lock);
  return m_strPlayListName;
}

void CPlayList::Remove(const std::string& strFileName)
{
  std::unique_lock lock(m_lock);
  int iOrder = -1;
  int position = 0;
  ivecItems it;
  it = m_vecItems.begin();
  while (it != m_vecItems.end() )
  {
    CFileItemPtr item = *it;
    if (item->GetPath() == strFileName)
    {
      iOrder = item->GetProgramCount();
      it = m_vecItems.erase(it);
      AnnounceRemove(position);
      //CLog::Log(LOGDEBUG,"PLAYLIST, removing item at order {}", iPos);
    }
    else
    {
      ++position;
      ++it;
    }
  }
  DecrementOrder(iOrder);
}

int CPlayList::FindOrder(int iOrder) const
{
  std::unique_lock lock(m_lock);
  for (int i = 0; i < size(); i++)
  {
    if (m_vecItems[i]->GetProgramCount() == iOrder)
      return i;
  }
  return -1;
}

// remove item from playlist by position
void CPlayList::Remove(int position)
{
  std::unique_lock lock(m_lock);
  int iOrder = -1;
  if (position >= 0 && position < (int)m_vecItems.size())
  {
    iOrder = m_vecItems[position]->GetProgramCount();
    m_vecItems.erase(m_vecItems.begin() + position);
  }
  DecrementOrder(iOrder);

  AnnounceRemove(position);
}

int CPlayList::RemoveDVDItems()
{
  std::unique_lock lock(m_lock);
  std::vector <std::string> vecFilenames;

  // Collect playlist items from DVD share
  ivecItems it;
  it = m_vecItems.begin();
  while (it != m_vecItems.end() )
  {
    CFileItemPtr item = *it;
    if (MUSIC::IsCDDA(*item) || item->IsOnDVD())
    {
      vecFilenames.push_back( item->GetPath() );
    }
    ++it;
  }

  // Delete them from playlist
  int nFileCount = vecFilenames.size();
  if ( nFileCount )
  {
    std::vector <std::string>::iterator it;
    it = vecFilenames.begin();
    while (it != vecFilenames.end() )
    {
      std::string& strFilename = *it;
      Remove( strFilename );
      ++it;
    }
    vecFilenames.erase( vecFilenames.begin(), vecFilenames.end() );
  }
  return nFileCount;
}

bool CPlayList::Swap(int position1, int position2)
{
  std::unique_lock lock(m_lock);
  if (
    (position1 < 0) ||
    (position2 < 0) ||
    (position1 >= size()) ||
    (position2 >= size())
  )
  {
    return false;
  }

  if (!IsShuffled())
  {
    // swap the ordinals before swapping the items!
    //CLog::Log(LOGDEBUG,"PLAYLIST swapping items at orders ({}, {})",m_vecItems[position1]->GetProgramCount(),m_vecItems[position2]->GetProgramCount());
    const int count1{m_vecItems[position1]->GetProgramCount()};
    m_vecItems[position1]->SetProgramCount(m_vecItems[position2]->GetProgramCount());
    m_vecItems[position2]->SetProgramCount(count1);
  }

  // swap the items
  std::swap(m_vecItems[position1], m_vecItems[position2]);
  return true;
}

void CPlayList::SetUnPlayable(int iItem)
{
  std::unique_lock lock(m_lock);
  if (iItem < 0 || iItem >= size())
  {
    CLog::Log(LOGWARNING, "Attempt to set unplayable index {}", iItem);
    return;
  }

  CFileItemPtr item = m_vecItems[iItem];
  if (!item->GetProperty("unplayable").asBoolean())
  {
    item->SetProperty("unplayable", true);
    m_iPlayableItems--;
  }
}


bool CPlayList::Load(const std::string& strFileName)
{
  Clear();
  {
    std::unique_lock lock(m_lock);
    m_strBasePath = URIUtils::GetDirectory(strFileName);
  }

  CFileStream file;
  if (!file.Open(strFileName))
    return false;

  if (file.GetLength() > 1024*1024)
  {
    CLog::Log(LOGWARNING, "{} - File is larger than 1 MB, most likely not a playlist",
              __FUNCTION__);
    return false;
  }

  return LoadData(file);
}

bool CPlayList::LoadData(std::istream &stream)
{
  // try to read as a string
  std::ostringstream ostr;
  ostr << stream.rdbuf();
  return LoadData(ostr.str());
}

bool CPlayList::LoadData(const std::string& strData)
{
  return false;
}

bool CPlayList::Expand(int position, bool* cancelled /* = nullptr */)
{
  // the playlist the item points to is read without the lock: it can wait for the network, and
  // other threads read this one meanwhile
  const CFileItemPtr item = Get(position);
  if (!item)
    return false;
  std::string path = item->GetDynPath();

  // (Hades: the interface goes on while a server is asked)
  std::unique_ptr<CPlayList> playlist;
  const CPlayListFactory::LoadResult loaded{CPlayListFactory::CreateAndLoad(*item, path, playlist)};
  if (cancelled)
    *cancelled = loaded == CPlayListFactory::LoadResult::CANCELLED;
  if (loaded != CPlayListFactory::LoadResult::LOADED)
    return false;

  // remove any item that points back to itself
  for (int i = 0;i<playlist->size();i++)
  {
    if (StringUtils::EqualsNoCase((*playlist)[i]->GetPath(), path))
    {
      playlist->Remove(i);
      i--;
    }
  }

  // @todo
  // never change original path (id) of a file item
  for (int i = 0;i<playlist->size();i++)
  {
    (*playlist)[i]->SetDynPath((*playlist)[i]->GetPath());
    (*playlist)[i]->SetPath(item->GetDynPath());
    // Only propagate parent's start offset if the loaded item doesn't already
    // have its own (e.g. a CUE sheet offset loaded from the playlist file).
    if (!(*playlist)[i]->HasProperty("item_start"))
      (*playlist)[i]->SetStartOffset(item->GetStartOffset());
    if (!(*playlist)[i]->HasProperty("BasePath"))
      (*playlist)[i]->SetProperty("BasePath", playlist->m_strBasePath);
  }

  if (playlist->size() <= 0)
    return false;

  std::unique_lock lock(m_lock);
  // another thread changed this playlist meanwhile: the item is not at that position any more
  if (Get(position) != item)
    return false;

  Remove(position);
  Insert(*playlist, position);
  return true;
}

void CPlayList::UpdateItem(const CFileItem *item)
{
  if (!item) return;

  std::unique_lock lock(m_lock);
  for (ivecItems it = m_vecItems.begin(); it != m_vecItems.end(); ++it)
  {
    const CFileItemPtr& playlistItem = *it;
    if (playlistItem->IsSamePath(item))
    {
      std::string temp = playlistItem->GetPath(); // save path, it may have been altered
      *playlistItem = *item;
      playlistItem->SetPath(temp);
      break;
    }
  }
}

const std::string& CPlayList::ResolveURL(const std::shared_ptr<CFileItem>& item) const
{
  if (MUSIC::IsMusicDb(*item) && item->HasMusicInfoTag())
    return item->GetMusicInfoTag()->GetURL();
  else
    return item->GetDynPath();
}

} // namespace KODI::PLAYLIST
