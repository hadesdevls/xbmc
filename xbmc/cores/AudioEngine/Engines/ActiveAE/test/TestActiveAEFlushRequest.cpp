/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEFlushRequest.h"

#include <atomic>
#include <thread>

#include <gtest/gtest.h>

using namespace std::chrono_literals;
using ActiveAE::CFlushRequest;

TEST(TestActiveAEFlushRequest, DoneOrTakenBack)
{
  CFlushRequest request;
  const unsigned int first = request.Make();
  EXPECT_TRUE(request.Begin(first));
  EXPECT_FALSE(request.Begin(first));
  EXPECT_FALSE(request.TakeBack());
  EXPECT_FALSE(request.WaitFinished(1ms));
  request.Finish();
  EXPECT_TRUE(request.WaitFinished(0ms));
  EXPECT_FALSE(request.TakeBack());

  const unsigned int second = request.Make();
  EXPECT_TRUE(request.TakeBack());
  EXPECT_FALSE(request.Begin(second));

  // one that was taken back is not the one that is asked after it
  const unsigned int third = request.Make();
  EXPECT_FALSE(request.Begin(second));
  EXPECT_TRUE(request.Begin(third));
  request.Finish();
}

//! Whatever the engine does and when, it flushes only while the caller waits for it
TEST(TestActiveAEFlushRequest, NeverWhileTheCallerGoesOn)
{
  CFlushRequest request;
  std::atomic<unsigned int> asked{0};
  std::atomic<bool> callerGoesOn{true};
  std::atomic<bool> stop{false};
  std::atomic<int> begun{0};
  std::atomic<int> wrong{0};

  std::thread engine(
      [&]()
      {
        while (!stop)
        {
          if (request.Begin(asked))
          {
            ++begun;
            wrong += callerGoesOn;
            std::this_thread::yield();
            wrong += callerGoesOn;
            request.Finish();
          }
        }
      });

  for (int i = 0; i < 20000; ++i)
  {
    callerGoesOn = false;
    asked = request.Make();
    if (i % 3)
      std::this_thread::yield();
    if (!request.TakeBack())
    {
      while (!request.WaitFinished(10ms))
      {
      }
    }
    callerGoesOn = true;
    if (i % 7 == 0)
      std::this_thread::yield();
  }
  stop = true;
  engine.join();
  EXPECT_EQ(0, wrong);
  EXPECT_GT(begun, 0);
}
