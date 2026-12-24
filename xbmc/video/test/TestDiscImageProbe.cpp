/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "ServiceBroker.h"
#include "jobs/JobManager.h"
#include "threads/Event.h"
#include "video/DiscImageProbe.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <string>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;
using namespace std::chrono_literals;

namespace
{
CFileItem Image()
{
  return CFileItem{"smb://nas/Films/Film.iso", false};
}

//! With a job manager of its own, as the images are read by jobs
class TestDiscImageProbe : public ::testing::Test
{
protected:
  void SetUp() override
  {
    m_previousJobManager = CServiceBroker::GetJobManager();
    CServiceBroker::RegisterJobManager(std::make_shared<CJobManager>());
  }

  void TearDown() override
  {
    CServiceBroker::GetJobManager()->CancelJobs();
    CServiceBroker::UnregisterJobManager();
    if (m_previousJobManager)
      CServiceBroker::RegisterJobManager(m_previousJobManager);
  }

private:
  std::shared_ptr<CJobManager> m_previousJobManager;
};
} // namespace

TEST_F(TestDiscImageProbe, AnImageIsReadOnceForAllItsMenus)
{
  std::atomic<int> reads{0};
  CDiscImageProbe probe{[&reads](const std::string& path) -> std::optional<bool>
                        {
                          ++reads;
                          return path.ends_with("Film.iso");
                        }};
  EXPECT_TRUE(probe.IsBluray(Image(), 10s));
  EXPECT_TRUE(probe.IsBluray(Image(), 10s));
  EXPECT_EQ(1, reads);

  const CFileItem dvd{"/media/Films/DVD.iso", false};
  EXPECT_FALSE(probe.IsBluray(dvd, 10s));
  EXPECT_FALSE(probe.IsBluray(dvd, 10s));
  EXPECT_EQ(2, reads);

  // Another image under the same name
  CFileItem replaced{Image()};
  replaced.SetSize(1234);
  EXPECT_TRUE(probe.IsBluray(replaced, 10s));
  EXPECT_EQ(3, reads);

  EXPECT_FALSE(probe.IsBluray(CFileItem{"smb://nas/Films/Film.mkv", false}, 10s));
  EXPECT_EQ(3, reads);
}

// As one on a disk that has to spin up: the menu opens without it, and the next one has it
TEST_F(TestDiscImageProbe, ASlowImageHoldsUpNoMenu)
{
  std::atomic<int> reads{0};
  CEvent spunUp{true};
  CEvent asked{true};
  CDiscImageProbe probe{[&](const std::string&) -> std::optional<bool>
                        {
                          ++reads;
                          asked.Set();
                          spunUp.Wait(5s);
                          return true;
                        }};
  const auto start{std::chrono::steady_clock::now()};
  EXPECT_FALSE(probe.IsBluray(Image(), 20ms));
  EXPECT_FALSE(probe.IsBluray(Image(), 20ms));
  EXPECT_LT(std::chrono::steady_clock::now() - start, 2s);

  ASSERT_TRUE(asked.Wait(10s));
  spunUp.Set();
  EXPECT_TRUE(probe.IsBluray(Image(), 10s));
  EXPECT_EQ(1, reads);
}

// As when its server is off: what isn't known isn't kept
TEST_F(TestDiscImageProbe, AnImageThatCannotBeReadIsAskedForAgain)
{
  std::atomic<int> reads{0};
  CDiscImageProbe probe{[&reads](const std::string&) -> std::optional<bool>
                        {
                          if (++reads == 1)
                            return std::nullopt;
                          return true;
                        }};
  EXPECT_FALSE(probe.IsBluray(Image(), 10s));
  EXPECT_TRUE(probe.IsBluray(Image(), 10s));
  EXPECT_EQ(2, reads);
}

TEST_F(TestDiscImageProbe, AnImageOfTheInternetIsNotRead)
{
  std::atomic<int> reads{0};
  CDiscImageProbe probe{[&reads](const std::string&) -> std::optional<bool>
                        {
                          ++reads;
                          return true;
                        }};
  EXPECT_FALSE(probe.IsBluray(CFileItem{"https://203.0.113.7/Film.iso", false}, 10s));
  EXPECT_FALSE(probe.IsBluray(CFileItem{"plugin://plugin.video.test/Film.iso", false}, 10s));
  EXPECT_EQ(0, reads);
}
