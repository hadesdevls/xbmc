/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "IProgressCallback.h"
#include "threads/Condition.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "threads/IRunnable.h"

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class CFileItem; typedef std::shared_ptr<CFileItem> CFileItemPtr;
class CFileItemList;
class CThread;

class IBackgroundLoaderObserver
{
public:
  virtual ~IBackgroundLoaderObserver() = default;
  virtual void OnItemLoaded(CFileItem* pItem) = 0;
};

class CBackgroundInfoLoader : public IRunnable
{
public:
  CBackgroundInfoLoader();
  ~CBackgroundInfoLoader() override;

  void Load(CFileItemList& items);
  bool IsLoading();
  void Run() override;
  void SetObserver(IBackgroundLoaderObserver* pObserver);
  void SetProgressCallback(IProgressCallback* pCallback);
  virtual bool LoadItem(CFileItem* pItem) { return false; }
  virtual bool LoadItemCached(CFileItem* pItem) { return false; }
  virtual bool LoadItemLookup(CFileItem* pItem) { return false; }

  /*!
   \brief Stops the loader thread and waits for it to end.
   \note Hades: what a loader reads for an item that is slow (a video file, for its stream details)
   is asked to stop as well, with m_stopReads (see LoadItemLookup() of CVideoThumbLoader), so that
   the wait lasts as long as a read in progress that cannot be interrupted, if there is one. After
   a moment the wait is written to the log with the item it is for, and the thread of the
   interface that waits keeps drawing, with the busy dialog (as it does for a directory that
   is slow to read).
   */
  void StopThread();
  void StopAsync(); // will ask loader to stop as soon as possible, but not block

  /*!
   \brief Keeps the loader thread away from an item for as long as it lives, so that another thread
   can read or change the item meanwhile. Waits only while the loader thread is working on that
   very item. The loader thread puts a held item aside and goes on with the other items, and loads
   it between them once it is released, at the latest after them.
   \note The item has to outlive the hold. A null item is not held.
   \note While the loader thread waits for a held item after the others, only stopping the loader
   wakes it; an abort of the progress callback does not.
   */
  class CItemHold
  {
  public:
    CItemHold(CBackgroundInfoLoader& loader, const CFileItem* item);
    ~CItemHold();

    CItemHold(const CItemHold&) = delete;
    CItemHold& operator=(const CItemHold&) = delete;

  private:
    CBackgroundInfoLoader& m_loader;
    const CFileItem* m_item{nullptr};
  };

  /*!
   \brief Reserve the gap between items without waiting for a lookup on the GUI thread.
   The current item and its observer finish first. If there is one, the loader calls
   ready once, outside its lock. The notification can outlive the hold. Do not capture
   the window or the item. The loader must outlive the hold.
   */
  class CListHold
  {
  public:
    CListHold(CBackgroundInfoLoader& loader, std::function<void()> ready);
    ~CListHold();

    CListHold(const CListHold&) = delete;
    CListHold& operator=(const CListHold&) = delete;

    bool Ready() const;
    bool IsReading(const CFileItem* item) const;

  private:
    CBackgroundInfoLoader& m_loader;
  };

protected:
  virtual void OnLoaderStart() {}
  virtual void OnLoaderFinish() {}

  CFileItemList* m_pVecItems{nullptr};
  std::vector<CFileItemPtr> m_vecItems; // FileItemList would delete the items and we only want to keep a reference.
  CCriticalSection m_lock;

  //! Hades: atomic, as the loader thread clears it (Reset()) while another thread reads it
  //! (IsLoading())
  std::atomic<bool> m_bIsLoading{false};
  //! Hades: atomic, as StopAsync() sets it from one thread while the loader thread reads it
  std::atomic<bool> m_bStop{true};
  /*!
   \brief Hades: set by StopAsync(), cleared by Load() and by StopThread() once the thread has
   ended. The reads that an item does of a file, from the loader thread, stop where they are when it
   is set (it is the stop of CDVDFileInfo::GetFileStreamDetails()). Not m_bStop, which is true
   as well while there is no loader at all, and an item that is loaded by LoadItem() without one
   has to read.
   */
  std::atomic<bool> m_stopReads{false};
  std::unique_ptr<CThread> m_thread{};

  IBackgroundLoaderObserver* m_pObserver{nullptr};
  IProgressCallback* m_pProgressCallback{nullptr};

private:
  enum class Stage
  {
    CACHED,
    LOOKUP
  };

  enum class ItemState
  {
    STARTED,
    HELD,
    STOPPED
  };

  void Reset();
  void RunStages();
  bool LoadReleasedItems(std::vector<CFileItemPtr>& heldBeforeCached,
                         std::vector<CFileItemPtr>& heldBeforeLookup);
  ItemState ProcessItem(Stage stage, CFileItem* item, bool waitWhileHeld);
  ItemState BeginItem(const CFileItem* item, bool waitWhileHeld);
  void EndItem();
  //! Hades: the wait of StopThread() for the loader thread to end
  void WaitForLoaderThread();

  //! Set when Run() has ended (set too while there is no loader thread to wait for)
  CEvent m_finished{true, true};

  CCriticalSection m_itemLock;
  unsigned int m_listHolds{0};
  std::vector<std::function<void()>> m_afterItem;
  XbmcThreads::ConditionVariable m_itemChanged;
  const CFileItem* m_currentItem{nullptr}; //!< item the loader thread is working on
  std::string m_currentName; //!< Hades: its path, redacted, for the log (guarded by m_itemLock)
  std::vector<const CFileItem*> m_heldItems; //!< items the loader thread has to leave alone
};

