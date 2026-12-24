/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEPeqImport.h"

#if defined(TARGET_LINUX)
#include "platform/posix/utils/FileHandle.h"

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#include <fcntl.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <atomic>
#include <string>

#include <gtest/gtest.h>

namespace
{
using namespace AE::PEQ;
const std::string FIRST = "Channel: R\nPreamp: -10 dB";

TEST(TestAEPeqImport, KeepsTheTextWithItsFilters)
{
  const std::string text = "Filter: ON PK Fc 1000 Hz Gain 12 dB Q 1\r\n# mine";
  const auto result = Import(text);
  ASSERT_TRUE(std::holds_alternative<Filters>(result));
  const auto& filters = std::get<Filters>(result);
  EXPECT_EQ(text, filters.text);
  EXPECT_DOUBLE_EQ(12, filters.loweredDb);
  EXPECT_EQ(1u, filters.profile.For(AE_CH_FL).effects.size());
  EXPECT_EQ(3u, std::get<Failure>(Import(FIRST + "\nUnknown: 1")).line);
}

#if defined(TARGET_LINUX)
class TestAEPeqLocal : public testing::Test
{
protected:
  void SetUp() override
  {
    auto pattern = (std::filesystem::temp_directory_path() / "peq-XXXXXX").string();
    ASSERT_NE(nullptr, mkdtemp(pattern.data()));
    folder = pattern;
    path = folder + "/Rear $5, left.txt";
    ASSERT_TRUE(Write(FIRST));
  }

  void TearDown() override
  {
    if (!folder.empty())
    {
      unlink((folder + "/alias").c_str());
      unlink((folder + "/link").c_str());
      unlink((folder + "/pipe").c_str());
      unlink(path.c_str());
      EXPECT_EQ(0, rmdir(folder.c_str()));
    }
  }

  bool Write(const std::string& text)
  {
    std::ofstream file(path, std::ios::binary);
    file << text;
    file.close();
    return file.good();
  }

  static bool Rejected(InputError expected, const ImportResult& result)
  {
    const auto* error = std::get_if<InputError>(&result);
    return error && *error == expected;
  }

  std::atomic<bool> stop{false};
  std::string folder;
  std::string path;
};

TEST_F(TestAEPeqLocal, ReadsEveryByteOfTheFileAsItIsNow)
{
  const std::string limit = std::string(MAX_BYTES - FIRST.size(), '\n') + FIRST;
  ASSERT_TRUE(Write(limit + "x"));
  KODI::UTILS::POSIX::CFileHandle watch(inotify_init1(IN_NONBLOCK | IN_CLOEXEC));
  ASSERT_TRUE(watch);
  ASSERT_GE(inotify_add_watch(watch, path.c_str(), IN_OPEN), 0);
  EXPECT_TRUE(Rejected(InputError::TOO_LARGE, LoadLocal(path, stop)));
  char events[4096];
  EXPECT_TRUE(read(watch, events, sizeof(events)) == -1 && errno == EAGAIN);

  ASSERT_TRUE(Write(limit));
  const auto exact = LoadLocal(path, stop);
  ASSERT_TRUE(std::holds_alternative<Filters>(exact));
  EXPECT_EQ(limit, std::get<Filters>(exact).text);
  EXPECT_EQ(-10, std::get<Filters>(exact).profile.For(AE_CH_FR).preDb);
  EXPECT_EQ(0, std::get<Filters>(exact).profile.For(AE_CH_FL).preDb);

  ASSERT_TRUE(Write(FIRST + "\nUnknown: 1"));
  const auto malformed = LoadLocal(path, stop);
  ASSERT_TRUE(std::holds_alternative<Failure>(malformed));
  EXPECT_EQ(3u, std::get<Failure>(malformed).line);
}

TEST_F(TestAEPeqLocal, DoesNotOpenRedirectedOrCancelledSelections)
{
  using KODI::UTILS::POSIX::CFileHandle;
  const auto alias = folder + "/alias";
  const auto link = folder + "/link";
  const auto fifo = folder + "/pipe";
  ASSERT_EQ(0, symlink(folder.c_str(), alias.c_str()));
  ASSERT_EQ(0, symlink(path.c_str(), link.c_str()));
  ASSERT_EQ(0, mkfifo(fifo.c_str(), 0600));
  // Even an incorrect blocking open can finish. Watch for an open itself
  // rather than accepting a later parse error as proof of rejection.
  CFileHandle peer(open(fifo.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC));
  ASSERT_TRUE(peer);
  ASSERT_EQ(1, write(peer, "x", 1));
  CFileHandle watch(inotify_init1(IN_NONBLOCK | IN_CLOEXEC));
  ASSERT_TRUE(watch);
  ASSERT_GE(inotify_add_watch(watch, path.c_str(), IN_OPEN), 0);
  ASSERT_GE(inotify_add_watch(watch, fifo.c_str(), IN_OPEN), 0);

  stop = true;
  EXPECT_TRUE(Rejected(InputError::CANCELLED, LoadLocal(path, stop)));
  stop = false;
  const auto leaf = path.substr(folder.size());
  const auto parent = folder.substr(folder.rfind('/'));
  const std::vector<std::string> rejected{
      "",       path.substr(1),           "file://" + path,        "/" + path,
      folder,   folder + "/missing",      folder + "/." + leaf,    folder + "/" + leaf,
      link,     alias + leaf,             path + "/",              folder + "/.." + parent + leaf,
      fifo,     path + '\0' + "suffix",   std::string(4096, '/')};
  for (const auto& name : rejected)
  {
    SCOPED_TRACE(name.size());
    EXPECT_TRUE(Rejected(InputError::UNREADABLE, LoadLocal(name, stop)));
  }
  char events[4096];
  EXPECT_TRUE(read(watch, events, sizeof(events)) == -1 && errno == EAGAIN);
  EXPECT_TRUE(std::holds_alternative<Filters>(LoadLocal(path, stop)));
  EXPECT_GT(read(watch, events, sizeof(events)), 0);
}
#endif
} // namespace
