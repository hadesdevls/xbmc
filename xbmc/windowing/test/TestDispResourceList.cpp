/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "windowing/gbm/DispResourceList.h"

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using KODI::WINDOWING::GBM::CDispResourceList;

namespace
{
// what a resource was told, in order: L (lost) and R (reset)
class CTold : public IDispResource
{
public:
  void OnLostDisplay() override
  {
    std::unique_lock lock(m_lock);
    m_told += 'L';
  }
  void OnResetDisplay() override
  {
    std::unique_lock lock(m_lock);
    m_told += 'R';
  }
  std::string Told()
  {
    std::unique_lock lock(m_lock);
    return m_told;
  }

private:
  std::mutex m_lock;
  std::string m_told;
};

// told in pairs: never two losses or two ends in a row, and an end only after a loss
bool InPairs(const std::string& told)
{
  char last = 'R';
  for (char c : told)
  {
    if (c == last)
      return false;
    last = c;
  }
  return true;
}
} // namespace

// A player made while the change of mode after the video before is on
TEST(TestDispResourceList, RegisteredWhileTheDisplayIsLost)
{
  std::atomic<bool> lost{false};
  CDispResourceList list(lost);
  CTold before;
  list.Register(&before);
  EXPECT_TRUE(list.TellLost());
  EXPECT_TRUE(lost);
  CTold player;
  list.Register(&player);
  EXPECT_EQ(player.Told(), "L");
  // the next change of mode, before the display is back, is not told again
  EXPECT_FALSE(list.TellLost());
  list.TellReset();
  EXPECT_FALSE(lost);
  EXPECT_EQ(before.Told(), "LR");
  EXPECT_EQ(player.Told(), "LR");
  list.Unregister(&player);
  list.Unregister(&before);
}

TEST(TestDispResourceList, RegisteredWithTheDisplayThere)
{
  std::atomic<bool> lost{false};
  CDispResourceList list(lost);
  CTold player;
  list.Register(&player);
  EXPECT_EQ(player.Told(), "");
  EXPECT_TRUE(list.TellLost());
  list.TellReset();
  EXPECT_EQ(player.Told(), "LR");
  list.Unregister(&player);
  EXPECT_TRUE(list.TellLost());
  EXPECT_EQ(player.Told(), "LR");
  list.TellReset();
}

// A resource that registers on another thread (the reference clock does) at any time of losses and
// ends: whatever it is told is in pairs, and it is lost at the end exactly when the display is
TEST(TestDispResourceList, RegisteredAtAnyTime)
{
  for (int round = 0; round < 200; ++round)
  {
    std::atomic<bool> lost{false};
    CDispResourceList list(lost);
    std::atomic<bool> stop{false};
    std::thread display(
        [&]
        {
          for (int i = 0; !stop || i % 2; ++i)
          {
            if (i % 2 == 0)
              list.TellLost();
            else
              list.TellReset();
          }
        });
    std::vector<CTold> players(8);
    for (CTold& player : players)
    {
      list.Register(&player);
      std::this_thread::yield();
    }
    stop = true;
    display.join();
    for (CTold& player : players)
    {
      const std::string told = player.Told();
      EXPECT_TRUE(InPairs(told)) << told;
      // the display is back at the end: the last that a player was told is an end, or nothing
      EXPECT_TRUE(told.empty() || told.back() == 'R') << told;
      list.Unregister(&player);
    }
  }
}
