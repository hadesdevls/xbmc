/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "platform/linux/LogQueue.h"
#include "platform/linux/QueuedLogSink.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <spdlog/logger.h>
#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/dist_sink.h>
#include <spdlog/sinks/dup_filter_sink.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace std::chrono_literals;

namespace
{
using Clock = std::chrono::steady_clock;

double Ms(Clock::duration time)
{
  return std::chrono::duration<double, std::milli>(time).count();
}

std::string Line(int number)
{
  return "line " + std::to_string(number) + " of the log\n";
}

std::string Lines(int from, int to)
{
  std::string all;
  for (int i = from; i < to; ++i)
    all += Line(i);
  return all;
}

struct TestLogQueue : testing::Test
{
  void SetUp() override
  {
    auto pattern = (std::filesystem::temp_directory_path() / "log-XXXXXX").string();
    ASSERT_NE(nullptr, mkdtemp(pattern.data()));
    folder = pattern;
    file = folder / "kodi.log";
    std::ofstream(file) << BOM;
  }
  void TearDown() override
  {
    EXPECT_FALSE(std::filesystem::exists(CLogQueue::MemoryFile(file)));
    if (!folder.empty())
      std::filesystem::remove_all(folder);
  }
  std::string Content() const
  {
    std::ifstream input(file, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(input), {}};
    EXPECT_TRUE(text.starts_with(BOM));
    return text.substr(std::min(text.size(), BOM.size()));
  }
  // What happens to the process of a Kodi, and how it ends
  static int InAnotherKodi(const std::function<void()>& what)
  {
    const pid_t child = fork();
    if (child == 0)
    {
      const rlimit none{0, 0};
      setrlimit(RLIMIT_CORE, &none);
      for (const int signal : {SIGSEGV, SIGABRT})
        std::signal(signal, SIG_DFL);
      what();
      _exit(0);
    }
    int status = -1;
    EXPECT_EQ(child, waitpid(child, &status, 0));
    return status;
  }

  static inline const std::string BOM{"\xEF\xBB\xBF"};
  std::filesystem::path folder, file;
};

// What the log had before, byte by byte: the times, the levels, the lines that are
// repeated and those that go on below.
TEST_F(TestLogQueue, WritesTheSameLog)
{
  const auto before = folder / "before.log";
  std::ofstream(before) << BOM;
  auto queue = CLogQueue::Create(file);
  ASSERT_TRUE(queue);
  EXPECT_TRUE(std::filesystem::exists(CLogQueue::MemoryFile(file)));
  {
    // (both behind the same filter: its own lines have the time at which it says them)
    auto same = std::make_shared<spdlog::sinks::dup_filter_sink_st>(10s);
    same->add_sink(std::make_shared<spdlog::sinks::basic_file_sink_st>(before.string(), false));
    same->add_sink(std::make_shared<CQueuedLogSink>(std::move(queue)));
    spdlog::sinks::dist_sink_mt all;
    all.add_sink(same);
    all.set_pattern("%Y-%m-%d %T.%e T:%-5t %7l <%n>: %v");
    const spdlog::log_clock::time_point start{std::chrono::seconds(1766361600)};
    for (int i = 0; i < 4000; ++i)
    {
      const std::string text = i % 7 < 3        ? "the same one"
                               : i % 11 == 0    ? "two\n                    lines"
                               : i % 1000 == 13 ? std::string(100000, 'x')
                                                : "number " + std::to_string(i);
      all.log({start + std::chrono::milliseconds(17 * i), {}, i % 5 ? "general" : "audio",
               static_cast<spdlog::level::level_enum>(i % 6), text});
      all.flush();
    }
  }
  std::ifstream input(before, std::ios::binary);
  const std::string wanted{std::istreambuf_iterator<char>(input), {}};
  EXPECT_GT(wanted.size(), 400000u);
  EXPECT_NE(std::string::npos, wanted.find("Skipped 2 duplicate messages.."));
  EXPECT_TRUE(wanted == BOM + Content());
}

// Each write takes 400 ms, as on the drive of issue #75 and worse. The threads that
// speak meanwhile do not notice, and each one's lines keep their order.
TEST_F(TestLogQueue, NobodyWaitsForTheDisk)
{
  std::atomic<int> writes{0};
  auto queue = CLogQueue::Create(file,
                                 [&writes](int fd, const void* data, size_t size)
                                 {
                                   ++writes;
                                   std::this_thread::sleep_for(400ms);
                                   return ::write(fd, data, size);
                                 });
  ASSERT_TRUE(queue);
  constexpr int THREADS = 4, EACH = 200;
  std::mutex log;
  std::vector<double> worst(THREADS);
  {
    std::vector<std::jthread> threads;
    for (int t = 0; t < THREADS; ++t)
      threads.emplace_back(
          [&, t]
          {
            for (int i = 0; i < EACH; ++i)
            {
              const auto start = Clock::now();
              {
                std::lock_guard lock(log);
                queue->Push(std::to_string(t) + ' ' + std::to_string(i) + '\n');
              }
              worst[t] = std::max(worst[t], Ms(Clock::now() - start));
              std::this_thread::sleep_for(5ms);
            }
          });
  }
  for (const double ms : worst)
    EXPECT_LT(ms, 250);
  queue.reset();
  EXPECT_GE(writes, 2);
  std::vector<int> next(THREADS, 0);
  std::ifstream input(file);
  input.ignore(BOM.size());
  for (int t, i; input >> t >> i;)
  {
    ASSERT_TRUE(t >= 0 && t < THREADS);
    EXPECT_EQ(next[t]++, i);
  }
  EXPECT_EQ(std::vector<int>(THREADS, EACH), next);
}

// A line is in the file at once when the disk is quick, with nobody saying another.
TEST_F(TestLogQueue, ALineAloneIsWritten)
{
  auto queue = CLogQueue::Create(file);
  ASSERT_TRUE(queue);
  for (int i = 0; i < 50; ++i)
  {
    queue->Push(Line(i));
    const auto start = Clock::now();
    while (Content() != Lines(0, i + 1) && Ms(Clock::now() - start) < 5000)
      std::this_thread::sleep_for(200us);
    ASSERT_EQ(Lines(0, i + 1), Content());
  }
}

// Nor is one that is said just when the thread goes to sleep, at any moment of
// it, left for the next one.
TEST_F(TestLogQueue, ALineWakesTheThreadThatGoesToSleep)
{
  std::atomic<int> written{0}, delay{0};
  auto queue = CLogQueue::Create(file,
                                 [&written, &delay](int, const void*, size_t size)
                                 {
                                   const int turns = delay;
                                   written += static_cast<int>(size);
                                   for (volatile int turn = 0; turn < turns; turn = turn + 1)
                                     ;
                                   return static_cast<ssize_t>(size);
                                 });
  ASSERT_TRUE(queue);
  for (int i = 0; i < 100000; ++i)
  {
    delay = i % 500;
    queue->Push("\n");
    long looks = 0;
    const auto start = Clock::now();
    while (written <= i && (++looks % 1000 != 0 || Ms(Clock::now() - start) < 5000))
      ;
    ASSERT_EQ(i + 1, written);
  }
}

// Kodi crashes, stops itself or is killed, with a disk that has written nothing of
// 500 lines, or a part that it did not get to note down.
TEST_F(TestLogQueue, WhatWasSaidOutlivesKodi)
{
  for (const int signal : {SIGSEGV, SIGABRT, SIGKILL})
    for (const size_t caught : {0u, 3000u})
    {
      SCOPED_TRACE(std::to_string(signal) + ' ' + std::to_string(caught));
      std::ofstream(file) << BOM;
      const int status = InAnotherKodi(
          [&]
          {
            std::atomic<bool> writing{false};
            auto queue = CLogQueue::Create(file,
                                           [&](int fd, const void* data, size_t size) -> ssize_t
                                           {
                                             if (size < 6000)
                                               return ::write(fd, data, size);
                                             if (caught)
                                               (void)!::write(fd, data, caught);
                                             writing = true;
                                             for (;;)
                                               pause();
                                           });
            queue->Push(Line(0));
            while (std::filesystem::file_size(file) == BOM.size())
              std::this_thread::sleep_for(1ms);
            queue->Push(Lines(1, 400));
            while (!writing)
              std::this_thread::sleep_for(1ms);
            for (int i = 400; i < 500; ++i)
              queue->Push(Line(i));
            kill(getpid(), signal);
            for (;;)
              pause();
          });
      EXPECT_TRUE(WIFSIGNALED(status) && WTERMSIG(status) == signal);
      EXPECT_EQ(Line(0).size() + caught, Content().size());
      EXPECT_TRUE(CLogQueue::Finish(file));
      EXPECT_EQ(Lines(0, 500), Content());
      EXPECT_FALSE(CLogQueue::Finish(file));
      EXPECT_EQ(Lines(0, 500), Content());
      // The next Kodi has a queue of its own.
      auto next = CLogQueue::Create(file);
      ASSERT_TRUE(next);
      next->Push(Line(500));
      next.reset();
      EXPECT_EQ(Lines(0, 501), Content());
    }
}

// Kodi ends well, and the disk does not answer: it does not wait for ever.
TEST_F(TestLogQueue, ADiskThatDoesNotAnswerDoesNotKeepKodi)
{
  const auto start = Clock::now();
  const int status = InAnotherKodi(
      [&]
      {
        auto queue = CLogQueue::Create(file,
                                       [](int, const void*, size_t) -> ssize_t
                                       {
                                         for (;;)
                                           pause();
                                       });
        for (int i = 0; i < 20; ++i)
          queue->Push(Line(i));
        queue.reset();
      });
  EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  EXPECT_LT(Ms(Clock::now() - start), 12000);
  EXPECT_EQ("", Content());
  EXPECT_TRUE(CLogQueue::Finish(file));
  EXPECT_EQ(Lines(0, 20), Content());
}

// The disk stops for so long that the memory fills up. The log says how many lines
// are missing, once, and where.
TEST_F(TestLogQueue, SaysHowManyLinesAreMissing)
{
  std::atomic<bool> stuck{true};
  auto queue = CLogQueue::Create(file,
                                 [&stuck](int fd, const void* data, size_t size)
                                 {
                                   while (stuck)
                                     std::this_thread::sleep_for(1ms);
                                   return ::write(fd, data, size);
                                 });
  ASSERT_TRUE(queue);
  CQueuedLogSink sink(std::move(queue));
  sink.set_pattern("%l %v");
  const std::string text(1000, 'x');
  const auto say = [&sink](const std::string& what)
  { sink.log({spdlog::log_clock::now(), {}, "general", spdlog::level::info, what}); };
  const int fit = CLogQueue::SIZE / (text.size() + 6);
  for (int i = 0; i < fit + 123; ++i)
    say(text);
  // (it says nothing while there is no room, and what comes meanwhile is missing too)
  stuck = false;
  const auto start = Clock::now();
  int after = 0;
  std::string content;
  do
  {
    say("after " + std::to_string(after++));
    std::this_thread::sleep_for(20ms);
    content = Content();
  } while (content.find("after") == std::string::npos && Ms(Clock::now() - start) < 20000);
  EXPECT_EQ(fit, std::count(content.begin(), content.end(), 'x') / 1000);
  const auto note = content.find("warning ");
  ASSERT_NE(std::string::npos, note);
  EXPECT_EQ(fit * (text.size() + 6), note);
  const int missing = std::stoi(content.substr(note + 8));
  const auto first = content.find("after ");
  EXPECT_EQ(123 + std::stoi(content.substr(first + 6)), missing);
  EXPECT_EQ("warning " + std::to_string(missing) +
                " lines are missing here: the disk of the log took too long\ninfo ",
            content.substr(note, first - note));
  EXPECT_EQ(std::string::npos, content.find("missing", note + 40));
}

// They are still missing if Kodi ends before it can say so.
TEST_F(TestLogQueue, SaysItAlsoWhenKodiIsGone)
{
  const std::string line = std::string(999, 'x') + '\n';
  const int fit = CLogQueue::SIZE / line.size();
  InAnotherKodi(
      [&]
      {
        auto queue = CLogQueue::Create(file,
                                       [](int, const void*, size_t) -> ssize_t
                                       {
                                         for (;;)
                                           pause();
                                       });
        for (int i = 0; i < fit + 45; ++i)
          queue->Push(line);
        kill(getpid(), SIGKILL);
      });
  EXPECT_TRUE(CLogQueue::Finish(file));
  const auto content = Content();
  EXPECT_EQ(fit * line.size(), content.find(' '));
  EXPECT_TRUE(content.ends_with(" 45 lines are missing here\n"));
}

// A full disk keeps the lines waiting, and they go in when there is room again.
TEST_F(TestLogQueue, AFullDiskIsTriedAgain)
{
  std::atomic<int> room{40};
  auto queue = CLogQueue::Create(file,
                                 [&room](int fd, const void* data, size_t size) -> ssize_t
                                 {
                                   const auto part = std::min(size, static_cast<size_t>(room));
                                   if (part == 0)
                                   {
                                     errno = ENOSPC;
                                     return -1;
                                   }
                                   room -= static_cast<int>(part);
                                   return ::write(fd, data, part);
                                 });
  ASSERT_TRUE(queue);
  for (int i = 0; i < 100; ++i)
    queue->Push(Line(i));
  std::this_thread::sleep_for(300ms);
  EXPECT_EQ(Lines(0, 100).substr(0, 40), Content());
  room = 1000000;
  const auto start = Clock::now();
  while (Content() != Lines(0, 100) && Ms(Clock::now() - start) < 10000)
    std::this_thread::sleep_for(20ms);
  EXPECT_EQ(Lines(0, 100), Content());
}

TEST_F(TestLogQueue, KeepsMoreThanItsMemoryInOrder)
{
  auto queue = CLogQueue::Create(file);
  ASSERT_TRUE(queue);
  // (sizes that do not divide the memory: the lines go round its end)
  constexpr int COUNT = 300000;
  for (int i = 0; i < COUNT; ++i)
  {
    queue->Push(Line(i));
    if (i % 1000 == 999)
      while (std::filesystem::file_size(file) + CLogQueue::SIZE / 2 < Lines(0, 1).size() * i)
        std::this_thread::sleep_for(1ms);
  }
  EXPECT_EQ(0u, queue->TakeMissing());
  queue.reset();
  EXPECT_TRUE(Lines(0, COUNT) == Content());
}

TEST_F(TestLogQueue, CutsWhatWouldPushOutTheRest)
{
  auto queue = CLogQueue::Create(file);
  ASSERT_TRUE(queue);
  queue->Push(Line(0));
  queue->Push(std::string(CLogQueue::SIZE * 2, 'x') + '\n');
  queue->Push(Line(1));
  queue.reset();
  const auto content = Content();
  EXPECT_EQ(Line(0).size() + CLogQueue::SIZE / 2 + Line(1).size(), content.size());
  EXPECT_TRUE(content.ends_with("x [cut here]\n" + Line(1)));
}

// Kodi forks to start a program, and says in the log that it could not.
TEST_F(TestLogQueue, AChildDoesNotTouchTheQueueOfItsParent)
{
  auto queue = CLogQueue::Create(file);
  ASSERT_TRUE(queue);
  for (int i = 0; i < 20; ++i)
  {
    const int status = InAnotherKodi([&] { queue->Push("child\n"); });
    EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  }
  std::string wanted;
  for (int i = 0; i < 20; ++i)
    wanted += "child\n";
  EXPECT_EQ(wanted, Content());
  queue->Push(Line(0));
  queue.reset();
  EXPECT_EQ(wanted + Line(0), Content());
}

TEST_F(TestLogQueue, IsOfOneKodi)
{
  auto queue = CLogQueue::Create(file);
  ASSERT_TRUE(queue);
  queue->Push(Line(0));
  // A second Kodi with the same log writes to the file itself, and does not take
  // the lines of this one.
  EXPECT_FALSE(CLogQueue::Create(file));
  EXPECT_FALSE(CLogQueue::Finish(file));
  EXPECT_TRUE(std::filesystem::exists(CLogQueue::MemoryFile(file)));
  // Another log has another one, however its folder is written.
  EXPECT_NE(CLogQueue::MemoryFile(file), CLogQueue::MemoryFile(folder / "other.log"));
  EXPECT_EQ(CLogQueue::MemoryFile(file), CLogQueue::MemoryFile(folder / "." / "kodi.log"));
  queue.reset();
  EXPECT_EQ(Line(0), Content());
  EXPECT_FALSE(CLogQueue::Create(folder / "nothing" / "kodi.log"));

  // What is not one of ours is not read as lines, and is not in the way either.
  const auto memory = CLogQueue::MemoryFile(file);
  std::ofstream(memory) << "something else";
  EXPECT_FALSE(CLogQueue::Finish(file));
  EXPECT_EQ(Line(0), Content());
  const auto other = folder / "other";
  std::ofstream(other) << "of another program";
  std::filesystem::create_symlink(other, memory);
  EXPECT_FALSE(CLogQueue::Finish(file));
  EXPECT_FALSE(CLogQueue::Create(file));
  EXPECT_EQ(18u, std::filesystem::file_size(other));
  std::filesystem::remove(memory);
}
} // unnamed namespace
