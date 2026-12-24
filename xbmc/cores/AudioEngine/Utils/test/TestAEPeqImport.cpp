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

#include <future>
#include <sstream>
#include <string>

#include <gtest/gtest.h>

namespace
{
using namespace AE::PEQ;
constexpr Limits LIMITS{6, 20, 0.1, 20, 18, -60, 0};
const Output OUTPUT{0, 11, 48000, {AE_CH_FL, AE_CH_FR}};
const std::string FIRST = "Channel: R\nPreamp: -10 dB";

Import::Result Load(const Selection::Ticket& ticket, const std::string& text)
{
  std::istringstream input(text);
  return ticket->Load(input, text.size());
}

TEST(TestAEPeqImport, RequiresTheWholeFileIncludingTheLastByte)
{
  Selection selection;
  selection.Bind(OUTPUT);
  auto read = [&](uint64_t length) {
    std::istringstream file(FIRST);
    return selection.Begin(LIMITS)->Load(file, length);
  };
  EXPECT_EQ(InputError::EXTRA_DATA, std::get<InputError>(read(FIRST.size() - 1)));
  EXPECT_EQ(InputError::SHORT_READ, std::get<InputError>(read(FIRST.size() + 1)));
  EXPECT_EQ(InputError::TOO_LARGE, std::get<InputError>(read(UINT64_MAX)));
  std::istringstream bad(FIRST);
  bad.setstate(std::ios::badbit);
  EXPECT_EQ(InputError::UNREADABLE,
            std::get<InputError>(selection.Begin(LIMITS)->Load(bad, FIRST.size())));
  const auto limit = std::string(MAX_BYTES - FIRST.size(), '\n') + FIRST;
  std::istringstream extra(limit + "x");
  EXPECT_EQ(InputError::EXTRA_DATA,
            std::get<InputError>(selection.Begin(LIMITS)->Load(extra, MAX_BYTES)));
  std::istringstream exact(limit);
  exact.exceptions(std::ios::badbit | std::ios::failbit);
  const auto ticket = selection.Begin(LIMITS);
  const auto valid = ticket->Load(exact, MAX_BYTES);
  ASSERT_TRUE(std::holds_alternative<Import::Candidate>(valid));
  EXPECT_EQ(InputError::ALREADY_READ, std::get<InputError>(Load(ticket, FIRST)));
  const auto& preview = std::get<Import::Candidate>(valid).Contents();
  EXPECT_EQ(0, preview.profile.channels[0].preDb);
  EXPECT_EQ(-10, preview.profile.channels[1].preDb);
  EXPECT_FALSE(selection.Current());
  EXPECT_FALSE(selection.CanUndo());
}

TEST(TestAEPeqImport, RejectedOrCancelledEditsKeepTheActiveProfileAndUndo)
{
  Selection selection;
  EXPECT_FALSE(selection.Begin(LIMITS));
  selection.Bind(OUTPUT);
  auto first = Load(selection.Begin(LIMITS), FIRST);
  ASSERT_TRUE(selection.Confirm(std::get<Import::Candidate>(first)));
  EXPECT_FALSE(selection.Confirm(std::get<Import::Candidate>(first)));
  const auto initial = selection.Current();
  ASSERT_TRUE(initial);
  auto broken = Load(selection.Begin(LIMITS), FIRST + "\nUnknown: 1");
  EXPECT_EQ(3u, std::get<Failure>(broken).line);
  auto loud = Load(selection.Begin(LIMITS), "Filter: ON PK Fc 1000 Hz Gain 12 dB Q 1");
  EXPECT_EQ(DesignError::Reason::INSUFFICIENT_HEADROOM, std::get<DesignError>(loud).reason);
  const auto edit = selection.Begin(LIMITS);
  auto candidate = Load(edit, "Preamp: -30 dB");
  EXPECT_TRUE(selection.Cancel(edit));
  EXPECT_FALSE(selection.Confirm(std::get<Import::Candidate>(candidate)));
  EXPECT_EQ(initial, selection.Current());
  ASSERT_TRUE(selection.Undo());
  EXPECT_FALSE(selection.Current());
  EXPECT_FALSE(selection.Undo());
}

TEST(TestAEPeqImport, APreviewBelongsOnlyToItsOriginalRequest)
{
  Selection first, second;
  first.Bind(OUTPUT);
  second.Bind(OUTPUT);
  const auto old = first.Begin(LIMITS);
  const auto stale = Load(old, FIRST);
  const auto current = first.Begin(LIMITS);
  ASSERT_TRUE(second.Begin(LIMITS));
  EXPECT_FALSE(first.Cancel(old));
  EXPECT_FALSE(first.Confirm(std::get<Import::Candidate>(stale)));
  EXPECT_FALSE(second.Confirm(std::get<Import::Candidate>(stale)));
  first.Bind(OUTPUT);
  EXPECT_TRUE(first.Pending(current));
  const auto ready = Load(current, "Preamp: -3 dB");
  ASSERT_TRUE(first.Confirm(std::get<Import::Candidate>(ready)));
  const auto previous = first.Current();
  const auto other = Load(first.Begin(LIMITS), FIRST);
  ASSERT_TRUE(first.Confirm(std::get<Import::Candidate>(other)));
  EXPECT_NE(previous, first.Current());
  EXPECT_TRUE(first.Undo());
  EXPECT_EQ(previous, first.Current());
  EXPECT_TRUE(first.Disable());
  EXPECT_FALSE(first.Current());
  EXPECT_TRUE(first.Undo());
  EXPECT_EQ(previous, first.Current());
}

TEST(TestAEPeqImport, ChangingTheDestinationDropsThePreviewAndBothSelections)
{
  for (const Output& target : {Output{1, 11, 48000, OUTPUT.layout},
                               Output{0, 12, 48000, OUTPUT.layout},
                               Output{0, 11, 44100, OUTPUT.layout},
                               Output{0, 11, 48000, {AE_CH_FR, AE_CH_FL}}})
  {
    Selection selection;
    selection.Bind(OUTPUT);
    const auto ready = Load(selection.Begin(LIMITS), FIRST);
    ASSERT_TRUE(selection.Confirm(std::get<Import::Candidate>(ready)));
    ASSERT_TRUE(selection.Disable());
    const auto pending = selection.Begin(LIMITS);
    const auto early = Load(pending, FIRST);
    selection.Bind(target);
    EXPECT_FALSE(selection.Pending(pending));
    EXPECT_FALSE(selection.Undo());
    selection.Bind(OUTPUT);
    EXPECT_FALSE(selection.Current());
    ASSERT_TRUE(selection.Begin(LIMITS));
    EXPECT_FALSE(selection.Confirm(std::get<Import::Candidate>(early)));
  }
  Selection selection;
  selection.Bind(Output{0, 0, 48000, OUTPUT.layout});
  EXPECT_FALSE(selection.Begin(LIMITS));
  selection.Bind(Output{-1, 11, 48000, OUTPUT.layout});
  EXPECT_FALSE(selection.Begin(LIMITS));
}

TEST(TestAEPeqImport, AWorkerCanOutliveTheDialogWithoutPublishingItsResult)
{
  std::future<Import::Result> future;
  std::promise<void> start;
  {
    Selection selection;
    selection.Bind(OUTPUT);
    const auto request = selection.Begin(LIMITS);
    future = std::async(std::launch::async, [request, gate = start.get_future()] {
      gate.wait();
      return Load(request, FIRST);
    });
  }
  start.set_value();
  const auto result = future.get();
  EXPECT_EQ(DesignError::Reason::CANCELLED, std::get<DesignError>(result).reason);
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
    selection.Bind(OUTPUT);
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

  static bool Rejected(InputError expected, const Import::Result& result)
  {
    const auto* error = std::get_if<InputError>(&result);
    return error && *error == expected;
  }

  Selection selection;
  std::string folder;
  std::string path;
};

TEST_F(TestAEPeqLocal, AWorkerReturnsOnlyAPreviewAndConsumesOneAttempt)
{
  const auto ticket = selection.Begin(LIMITS);
  auto worker = std::async(std::launch::async, [ticket, name = path] {
    return LoadLocal(*ticket, name);
  });
  const auto result = worker.get();
  ASSERT_TRUE(std::holds_alternative<Import::Candidate>(result));
  EXPECT_TRUE(selection.Pending(ticket));
  EXPECT_FALSE(selection.Current());
  EXPECT_FALSE(selection.CanUndo());
  EXPECT_TRUE(Rejected(InputError::ALREADY_READ, Load(ticket, FIRST)));
  EXPECT_TRUE(Rejected(InputError::ALREADY_READ, LoadLocal(*ticket, path)));
  const auto& candidate = std::get<Import::Candidate>(result);
  EXPECT_EQ(-10, candidate.Contents().profile.channels[1].preDb);
  ASSERT_TRUE(selection.Confirm(candidate));
  EXPECT_FALSE(selection.Confirm(candidate));
  const auto active = selection.Current();
  const auto next = selection.Begin(LIMITS);
  ASSERT_TRUE(std::holds_alternative<Import::Candidate>(Load(next, FIRST)));
  EXPECT_TRUE(Rejected(InputError::ALREADY_READ, LoadLocal(*next, path)));
  const auto stale = LoadLocal(*selection.Begin(LIMITS), path);
  ASSERT_TRUE(std::holds_alternative<Import::Candidate>(stale));
  ASSERT_TRUE(selection.Begin(LIMITS));
  EXPECT_FALSE(selection.Confirm(std::get<Import::Candidate>(stale)));
  EXPECT_EQ(active, selection.Current());
  EXPECT_TRUE(selection.Undo());
  EXPECT_FALSE(selection.Current());
}

TEST_F(TestAEPeqLocal, OnlyAFreshSelectionReadsAnEditedFile)
{
  const std::string limit = std::string(MAX_BYTES - FIRST.size(), '\n') + FIRST;
  ASSERT_TRUE(Write(limit + "x"));
  KODI::UTILS::POSIX::CFileHandle watch(inotify_init1(IN_NONBLOCK | IN_CLOEXEC));
  ASSERT_TRUE(watch);
  ASSERT_GE(inotify_add_watch(watch, path.c_str(), IN_OPEN), 0);
  const auto oversized = selection.Begin(LIMITS);
  EXPECT_TRUE(Rejected(InputError::TOO_LARGE, LoadLocal(*oversized, path)));
  char events[4096];
  EXPECT_TRUE(read(watch, events, sizeof(events)) == -1 && errno == EAGAIN);
  ASSERT_TRUE(Write(limit));
  EXPECT_TRUE(Rejected(InputError::ALREADY_READ, LoadLocal(*oversized, path)));
  auto load = [&] { return LoadLocal(*selection.Begin(LIMITS), path); };
  const auto exact = load();
  ASSERT_TRUE(std::holds_alternative<Import::Candidate>(exact));
  ASSERT_TRUE(selection.Confirm(std::get<Import::Candidate>(exact)));
  const auto active = selection.Current();
  ASSERT_TRUE(Write(FIRST + "\nUnknown: 1"));
  const auto malformed = load();
  ASSERT_TRUE(std::holds_alternative<Failure>(malformed));
  EXPECT_EQ(3u, std::get<Failure>(malformed).line);
  ASSERT_TRUE(Write("Filter: ON PK Fc 1000 Hz Gain 12 dB Q 1"));
  const auto loud = load();
  ASSERT_TRUE(std::holds_alternative<DesignError>(loud));
  EXPECT_EQ(DesignError::Reason::INSUFFICIENT_HEADROOM, std::get<DesignError>(loud).reason);
  ASSERT_TRUE(Write("Preamp: -20 dB"));
  const auto changed = load();
  ASSERT_TRUE(std::holds_alternative<Import::Candidate>(changed));
  EXPECT_EQ(-20, std::get<Import::Candidate>(changed).Contents().profile.channels[0].preDb);
  EXPECT_EQ(active, selection.Current());
  EXPECT_TRUE(selection.CanUndo());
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

  const auto cancelled = selection.Begin(LIMITS);
  ASSERT_TRUE(selection.Cancel(cancelled));
  const auto stopped = LoadLocal(*cancelled, path);
  EXPECT_EQ(DesignError::Reason::CANCELLED, std::get<DesignError>(stopped).reason);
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
    const auto ticket = selection.Begin(LIMITS);
    const auto result = LoadLocal(*ticket, name);
    ASSERT_TRUE(std::holds_alternative<InputError>(result));
    EXPECT_EQ(InputError::UNREADABLE, std::get<InputError>(result));
    EXPECT_EQ(InputError::ALREADY_READ, std::get<InputError>(LoadLocal(*ticket, path)));
  }
  char events[4096];
  EXPECT_TRUE(read(watch, events, sizeof(events)) == -1 && errno == EAGAIN);
  const auto accepted = LoadLocal(*selection.Begin(LIMITS), path);
  EXPECT_TRUE(std::holds_alternative<Import::Candidate>(accepted));
  EXPECT_GT(read(watch, events, sizeof(events)), 0);
}
#endif
} // namespace
