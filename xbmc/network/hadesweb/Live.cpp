/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Live.h"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <utility>

#include <pthread.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

using namespace std::chrono_literals;

namespace HADESWEB
{
namespace
{
constexpr auto LOOK_EVERY = 6ms; //!< a picture of a film lasts 42
constexpr auto ALONE = 2000ms; //!< the thread stays for this long with nobody there
constexpr int64_t KEEP_MS = 500;

int64_t Clock()
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
} // namespace

void CLive::Ask(const LiveAsk& ask, Answer answer)
{
  const std::lock_guard lock(m_lock);
  if (m_stop)
    return;
  m_came.push_back({ask, std::move(answer), Clock()});
  if (!m_runs)
  {
    if (m_thread.joinable())
      m_thread.join(); // (it ended already: it does nothing after it says that it does not run)
    m_runs = true;
    m_thread = std::thread(&CLive::Process, this);
  }
  m_wake.notify_one();
}

void CLive::Stop()
{
  {
    const std::lock_guard lock(m_lock);
    m_stop = true;
  }
  m_wake.notify_one();
  if (m_thread.joinable())
    m_thread.join();
  const std::lock_guard lock(m_lock);
  m_came.clear();
  m_stop = m_runs = false;
}

void CLive::Process()
{
  pthread_setname_np(pthread_self(), "HadesLive");
  // (what plays goes before, on a PC that is short of time)
  setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 10);
  m_source.Begin();
  int64_t kept = 0;
  std::vector<Phone> phones;
  for (;;)
  {
    size_t anew = phones.size();
    {
      std::unique_lock lock(m_lock);
      m_wake.wait_for(lock, phones.empty() ? ALONE : LOOK_EVERY, [this] { return m_stop || !m_came.empty(); });
      if (m_stop || (phones.empty() && m_came.empty()))
      {
        m_runs = false;
        return;
      }
      std::ranges::move(m_came, std::back_inserter(phones));
      m_came.clear();
    }
    const int64_t clock = Clock();
    if (clock - kept >= KEEP_MS)
    {
      kept = clock;
      m_source.Keep();
    }
    for (; anew < phones.size(); ++anew)
      if (phones[anew].ask.picture)
        m_source.Want(phones[anew].ask.size);
    const auto now = m_source.Take(std::ranges::any_of(phones, [](const Phone& phone) { return phone.ask.picture; }));
    std::erase_if(phones, [&](const Phone& phone) { return Give(phone, now, clock); });
  }
}

//! \return this phone has its answer
bool CLive::Give(const Phone& phone, const ILiveSource::Now& now, int64_t clock)
{
  const LiveAsk& ask = phone.ask;
  const auto plays = m_source.Is();
  const bool video = plays == ILiveSource::Plays::VIDEO, newer = video && now.numbers && LiveAsk::Told(now.numbers) != ask.has;
  if (!newer && clock - phone.since < HOLD_MS)
    return false;
  ILiveSource::Told told;
  if (newer)
    told = m_source.Tell(ask, true, ask.picture && now.picture > ask.Has(now.numbers));
  else if (video && ask.graphs & LiveAsk::LAST)
    told = m_source.Tell(ask, false, false);
  else if (plays == ILiveSource::Plays::NOTHING)
    told.said = R"({"state":"none"})";
  if (!newer && told.parts.empty() && told.said == "{}")
  {
    phone.answer(Result::NOTHING, {});
    return true;
  }
  std::string said = "{\"g\":" + std::to_string(newer ? LiveAsk::Told(now.numbers) : ask.has) + ",\"held\":" +
                     std::to_string(Clock() - phone.since) + ",\"with\":[";
  size_t size = 4;
  for (const auto& part : told.parts)
  {
    said += (&part == told.parts.data() ? "[\"" : ",[\"") + part.name + "\"," + std::to_string(part.bytes.size()) + "]";
    size += part.bytes.size();
  }
  said += told.said.size() > 2 ? "]," + told.said.substr(1) : "]}";
  size += said.size();
  Bytes all;
  all.reserve(size);
  for (int i = 0; i < 4; ++i)
    all.push_back(static_cast<uint8_t>(said.size() >> 8 * i));
  all.insert(all.end(), said.begin(), said.end());
  for (const auto& part : told.parts)
    all.insert(all.end(), part.bytes.begin(), part.bytes.end());
  phone.answer(Result::DONE, std::move(all));
  return true;
}
} // namespace HADESWEB
