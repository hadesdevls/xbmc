/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "BackgroundInfoLoader.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "test/MtTestUtils.h"
#include "threads/Event.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using namespace std::chrono_literals;

namespace
{
class CRecordingLoader : public CBackgroundInfoLoader
{
public:
  ~CRecordingLoader() override { StopThread(); }

  bool LoadItemCached(CFileItem* item) override { return Record("cached:", *item); }
  bool LoadItemLookup(CFileItem* item) override
  {
    if (item == m_blockLookupOf)
    {
      m_lookupStarted.Set();
      m_continueLookup.Wait();
    }
    return Record("lookup:", *item);
  }

  std::vector<std::string> Calls()
  {
    std::unique_lock lock(m_callsLock);
    return m_calls;
  }

  const CFileItem* m_blockLookupOf{nullptr};
  CEvent m_lookupStarted;
  CEvent m_continueLookup;

private:
  bool Record(const std::string& stage, const CFileItem& item)
  {
    std::unique_lock lock(m_callsLock);
    m_calls.emplace_back(stage + item.GetPath());
    return false;
  }

  CCriticalSection m_callsLock;
  std::vector<std::string> m_calls;
};

void AddItems(CFileItemList& items)
{
  items.Add(std::make_shared<CFileItem>("a", false));
  items.Add(std::make_shared<CFileItem>("b", false));
}
} // namespace

TEST(TestBackgroundInfoLoader, HeldItemIsLoadedAfterRelease)
{
  CFileItemList items;
  AddItems(items);
  CRecordingLoader loader;
  {
    const CBackgroundInfoLoader::CItemHold hold{loader, items[0].get()};
    loader.Load(items);
    ASSERT_TRUE(ConditionPoll::poll([&loader] { return loader.Calls().size() >= 2; }));
    EXPECT_EQ(loader.Calls(), (std::vector<std::string>{"cached:b", "lookup:b"}));
  }
  ASSERT_TRUE(ConditionPoll::poll([&loader] { return !loader.IsLoading(); }));
  EXPECT_EQ(loader.Calls(),
            (std::vector<std::string>{"cached:b", "lookup:b", "cached:a", "lookup:a"}));
}

TEST(TestBackgroundInfoLoader, HoldWaitsOnlyForItemInProgress)
{
  CFileItemList items;
  AddItems(items);
  CRecordingLoader loader;
  loader.m_blockLookupOf = items[0].get();
  loader.Load(items);
  ASSERT_TRUE(loader.m_lookupStarted.Wait(5s));

  {
    // not the item in progress, so no wait
    const CBackgroundInfoLoader::CItemHold hold{loader, items[1].get()};
  }

  std::atomic<bool> held{false};
  std::thread holder(
      [&]
      {
        const CBackgroundInfoLoader::CItemHold hold{loader, items[0].get()};
        held = true;
      });
  std::this_thread::sleep_for(200ms);
  EXPECT_FALSE(held);
  loader.m_continueLookup.Set();
  holder.join();
  EXPECT_TRUE(held);
}

TEST(TestBackgroundInfoLoader, ListUpdateWaitsForObserverWithoutBlockingCaller)
{
  class CLoader : public CBackgroundInfoLoader, public IBackgroundLoaderObserver
  {
  public:
    ~CLoader() override { StopThread(); }

    bool LoadItemLookup(CFileItem*) override { return ++lookups == 1; }
    void OnItemLoaded(CFileItem*) override
    {
      entered.Set();
      timedOut = !released.Wait(5s);
    }

    CEvent entered;
    CEvent released;
    std::atomic<bool> timedOut{false};
    std::atomic<int> lookups{0};
  };

  CFileItemList items;
  AddItems(items);
  CEvent ready;
  CLoader loader;
  loader.SetObserver(&loader);
  loader.Load(items);
  ASSERT_TRUE(loader.entered.Wait(5s));
  {
    const CBackgroundInfoLoader::CListHold hold(loader, [&ready] { ready.Set(); });
    EXPECT_TRUE(hold.IsReading(items[0].get()));
    EXPECT_FALSE(hold.IsReading(items[1].get()));
    EXPECT_FALSE(hold.Ready());
    loader.released.Set();
    EXPECT_TRUE(ready.Wait(5s));
    EXPECT_TRUE(hold.Ready());
    EXPECT_EQ(loader.lookups.load(), 1);
  }
  ASSERT_TRUE(ConditionPoll::poll([&loader] { return !loader.IsLoading(); }));
  EXPECT_FALSE(loader.timedOut);
  EXPECT_EQ(loader.lookups.load(), 2);
}

TEST(TestBackgroundInfoLoader, StoppingReleasesTheWorkerWhileTheListIsReserved)
{
  class CLoader : public CRecordingLoader
  {
  public:
    ~CLoader() override { StopThread(); }
    void OnLoaderStart() override { started.Set(); }
    CEvent started;
  };

  CFileItemList items;
  AddItems(items);
  CEvent ready;
  CLoader loader;
  const CBackgroundInfoLoader::CListHold hold(loader, [&ready] { ready.Set(); });
  EXPECT_TRUE(hold.Ready());
  loader.Load(items);
  ASSERT_TRUE(loader.started.Wait(5s));
  loader.StopAsync();
  EXPECT_TRUE(ConditionPoll::poll(2000, [&loader] { return !loader.IsLoading(); }));
  EXPECT_TRUE(loader.Calls().empty());
  EXPECT_FALSE(ready.Wait(0ms));
}

TEST(TestBackgroundInfoLoader, StopWakesWaitForHeldItem)
{
  CFileItemList items;
  AddItems(items);
  CRecordingLoader loader;
  const CBackgroundInfoLoader::CItemHold hold{loader, items[0].get()};
  loader.Load(items);
  ASSERT_TRUE(ConditionPoll::poll([&loader] { return loader.Calls().size() >= 2; }));

  // the loader thread waits for the held item now and must return without it
  loader.StopThread();
  EXPECT_FALSE(loader.IsLoading());
  EXPECT_EQ(loader.Calls(), (std::vector<std::string>{"cached:b", "lookup:b"}));
}

TEST(TestBackgroundInfoLoader, ItemHeldTwiceIsLoadedAfterBothHolds)
{
  CFileItemList items;
  AddItems(items);
  CRecordingLoader loader;
  {
    const CBackgroundInfoLoader::CItemHold outer{loader, items[0].get()};
    {
      const CBackgroundInfoLoader::CItemHold inner{loader, items[0].get()};
      loader.Load(items);
      ASSERT_TRUE(ConditionPoll::poll([&loader] { return loader.Calls().size() >= 2; }));
    }
    std::this_thread::sleep_for(200ms);
    EXPECT_EQ(loader.Calls(), (std::vector<std::string>{"cached:b", "lookup:b"}));
  }
  ASSERT_TRUE(ConditionPoll::poll([&loader] { return !loader.IsLoading(); }));
  EXPECT_EQ(loader.Calls(),
            (std::vector<std::string>{"cached:b", "lookup:b", "cached:a", "lookup:a"}));
}

namespace
{
//! An item that reads a file: the read ends when the file answers, and, if it looks at the flag as
//! the demuxer of a probe does, when the loader is asked to stop. A read that was stopped stores
//! nothing.
class CReadingLoader : public CBackgroundInfoLoader
{
public:
  explicit CReadingLoader(bool stopsTheRead) : m_stopsTheRead(stopsTheRead) {}
  ~CReadingLoader() override { StopThread(); }

  bool LoadItemLookup(CFileItem* item) override
  {
    if (item->GetPath() != "slow")
    {
      ++m_stored;
      return true;
    }
    m_reading.Set();
    while (!m_answered && !(m_stopsTheRead && m_stopReads))
      std::this_thread::sleep_for(1ms);
    if (!m_answered)
    {
      m_stopped = true;
      return false;
    }
    ++m_stored;
    return true;
  }

  bool Stopping() const { return m_stopReads; }

  CEvent m_reading;
  std::atomic<bool> m_answered{false};
  std::atomic<bool> m_stopped{false};
  std::atomic<int> m_stored{0};

private:
  const bool m_stopsTheRead;
};

void AddItemsWithSlow(CFileItemList& items)
{
  items.Add(std::make_shared<CFileItem>("a", false));
  items.Add(std::make_shared<CFileItem>("slow", false));
  items.Add(std::make_shared<CFileItem>("b", false));
}
} // namespace

TEST(TestBackgroundInfoLoader, StopEndsTheReadOfTheItemInProgress)
{
  CFileItemList items;
  AddItemsWithSlow(items);
  CReadingLoader loader{true};
  loader.Load(items);
  ASSERT_TRUE(loader.m_reading.Wait(5s));

  const auto start{std::chrono::steady_clock::now()};
  loader.StopThread();
  EXPECT_LT(std::chrono::steady_clock::now() - start, 250ms);
  EXPECT_TRUE(loader.m_stopped);
  // the item that was stopped and the one after it stored nothing
  EXPECT_EQ(loader.m_stored, 1);
  EXPECT_FALSE(loader.IsLoading());
}

TEST(TestBackgroundInfoLoader, StopWaitsForAReadThatCannotBeStopped)
{
  CFileItemList items;
  AddItemsWithSlow(items);
  CReadingLoader loader{false};
  loader.Load(items);
  ASSERT_TRUE(loader.m_reading.Wait(5s));

  std::thread drive(
      [&loader]
      {
        std::this_thread::sleep_for(500ms);
        loader.m_answered = true;
      });
  const auto start{std::chrono::steady_clock::now()};
  loader.StopThread();
  EXPECT_GE(std::chrono::steady_clock::now() - start, 450ms);
  drive.join();
  EXPECT_FALSE(loader.IsLoading());
}

TEST(TestBackgroundInfoLoader, LoadAfterStopReadsTheItemInFull)
{
  CFileItemList items;
  AddItemsWithSlow(items);
  CReadingLoader loader{true};
  loader.Load(items);
  ASSERT_TRUE(loader.m_reading.Wait(5s));
  loader.StopThread();
  ASSERT_TRUE(loader.m_stopped);

  loader.m_stopped = false;
  loader.m_answered = true;
  loader.Load(items);
  ASSERT_TRUE(ConditionPoll::poll([&loader] { return !loader.IsLoading(); }));
  EXPECT_FALSE(loader.m_stopped);
  // "a" before, then "a", "slow" and "b"
  EXPECT_EQ(loader.m_stored, 4);
}

TEST(TestBackgroundInfoLoader, StopOfReadsEndsWithTheLoader)
{
  // an item that is loaded by LoadItem() with no loader thread (there are such callers) must read
  CReadingLoader loader{true};
  loader.StopThread();
  EXPECT_FALSE(loader.Stopping());

  CFileItemList items;
  AddItemsWithSlow(items);
  loader.Load(items);
  ASSERT_TRUE(loader.m_reading.Wait(5s));
  loader.StopAsync();
  EXPECT_TRUE(loader.Stopping());
  loader.StopThread();
  EXPECT_FALSE(loader.Stopping());
}
