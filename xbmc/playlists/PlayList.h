/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "PlayListTypes.h"
#include "threads/CriticalSection.h"

#include <memory>
#include <string>
#include <vector>

class CFileItem;
class CFileItemList;

namespace KODI::PLAYLIST
{

/*!
 * \brief A list of items to play.
 *
 * The two playlists of CPlayListPlayer are read and changed on more than one thread: the main
 * thread, the threads of Python add-ons (xbmc.PlayList), the GUI info of a Python add-on and the
 * jobs that list them (playlistvideo://, playlistmusic://). Every method takes the lock of the
 * playlist, so the list and its values are never read while another thread changes them.
 *
 * A caller that reads more than one item, or an index it got before, does it with one call:
 * GetItems() for all of them, Get() for one. Both keep the items alive after the playlist changes.
 * The fields of an item are not guarded by this lock: the main thread reads and changes them with
 * the frame move guard of the application held, and another thread reads or changes them with it
 * held too (CFrameMoveGuardLock), or reads a copy made with it held.
 *
 * A format that loads or saves a playlist (CPlayListM3U...) does it on its own object, which no
 * other thread sees, so it uses the members directly.
 */
class CPlayList
{
public:
  explicit CPlayList(Id id = Id::TYPE_NONE);
  CPlayList(const CPlayList& playlist);
  CPlayList& operator=(const CPlayList& playlist);
  virtual ~CPlayList(void) = default;
  virtual bool Load(const std::string& strFileName);
  virtual bool LoadData(std::istream &stream);
  virtual bool LoadData(const std::string& strData);
  virtual void Save(const std::string& strFileName) const {};

  void Add(const CPlayList& playlist);
  void Add(const std::shared_ptr<CFileItem>& pItem);
  void Add(const CFileItemList& items);

  // for Party Mode
  void Insert(const CPlayList& playlist, int iPosition = -1);
  void Insert(const CFileItemList& items, int iPosition = -1);
  void Insert(const std::shared_ptr<CFileItem>& item, int iPosition = -1);

  int FindOrder(int iOrder) const;
  std::string GetName() const;
  void Remove(const std::string& strFileName);
  void Remove(int position);
  bool Swap(int position1, int position2);
  // expands any playlist at position into this playlist (Hades: cancelled, if given, is true when
  // the user cancelled the wait for the server of that playlist)
  bool Expand(int position, bool* cancelled = nullptr);
  void Clear();
  int size() const;
  int RemoveDVDItems();

  const std::shared_ptr<CFileItem> operator[](int iItem) const;
  std::shared_ptr<CFileItem> operator[](int iItem);

  /*!
   * \brief The item at a position, or nullptr if there is none: another thread may have changed
   * the playlist since the caller got the position.
   */
  std::shared_ptr<CFileItem> Get(int position) const;

  /*!
   * \brief All the items, in their order, as they are at one moment.
   */
  std::vector<std::shared_ptr<CFileItem>> GetItems() const;

  void Shuffle(int iPosition = 0);
  void UnShuffle();
  bool IsShuffled() const;

  void SetPlayed(bool bPlayed);
  bool WasPlayed() const;

  void SetUnPlayable(int iItem);
  int GetPlayable() const;

  void UpdateItem(const CFileItem *item);

  const std::string& ResolveURL(const std::shared_ptr<CFileItem>& item) const;

protected:
  Id m_id;
  std::string m_strPlayListName;
  std::string m_strBasePath;
  int m_iPlayableItems;
  bool m_bShuffled;
  bool m_bWasPlayed;

//  CFileItemList m_vecItems;
  std::vector<std::shared_ptr<CFileItem>> m_vecItems;
  typedef std::vector<std::shared_ptr<CFileItem>>::iterator ivecItems;

private:
  void Add(const std::shared_ptr<CFileItem>& item, int iPosition, int iOrderOffset);
  void InsertItems(const std::vector<std::shared_ptr<CFileItem>>& items, int iPosition);
  void DecrementOrder(int iOrder);
  void IncrementOrder(int iPosition, int iOrder);

  void AnnounceRemove(int pos);
  void AnnounceClear();
  void AnnounceAdd(const std::shared_ptr<CFileItem>& item, int pos);

  // guards the members above; recursive, as a method calls the others
  mutable CCriticalSection m_lock;
};

typedef std::shared_ptr<CPlayList> CPlayListPtr;

} // namespace KODI::PLAYLIST
