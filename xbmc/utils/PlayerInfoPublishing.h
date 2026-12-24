/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/PlayerInfoFrame.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>

namespace KODI::UTILS::PLAYERINFO
{

//! The legacy request for playback details on the Home window.
constexpr const char* CHECK_RUNNING_PROPERTY = "hades.check.running";

//! The original check flag stays available for existing clients. A Python
//! Window for Home can also hold a request for its own lifetime. Independent
//! periodic clients renew their own name, normally once per second.
constexpr const char* DETAIL_API = "hades.info.api";
constexpr const char* SCOPED_REQUEST = "hades.info.request";
constexpr const char* DETAIL_REVISION = "hades.info.revision";
constexpr const char* DETAIL_SAMPLE = "hades.info.sample";
constexpr std::string_view DETAIL_PREFIX{"hades.info.request."};

struct ScopedRequest
{
  mutable std::atomic<bool> valid{true};
};

//! Home owns the registry. The property lock protects its requests and revision.
//! A proxy can still check its validity after Home has gone.
class CReaders
{
public:
  using Time = std::chrono::steady_clock::time_point;
  static constexpr auto LIFETIME = std::chrono::seconds{3};
  static constexpr std::size_t MAX_READERS = 16;
  static constexpr std::size_t MAX_NAME = 64;

  ~CReaders()
  {
    m_lifetime->valid = false;
    Invalidate();
  }

  std::shared_ptr<const ScopedRequest> Lifetime() const { return m_lifetime; }

  std::shared_ptr<const ScopedRequest> Acquire()
  {
    auto request = m_request.lock();
    if (!request)
    {
      request = std::make_shared<const ScopedRequest>();
      m_request = request;
    }
    return request;
  }

  void Set(const std::string& key, bool enable, Time now)
  {
    if (!Valid(key))
      return;
    if (!enable)
    {
      m_named.erase(key);
      return;
    }
    Expire(now);
    if (m_named.size() < MAX_READERS || m_named.contains(key))
      m_named[key] = now + LIFETIME;
  }

  bool Requested(Time now)
  {
    Expire(now);
    return !m_named.empty() || !m_request.expired();
  }

  std::string Read(const std::string& key, Time now) const
  {
    if (key == DETAIL_SAMPLE)
      return m_sample ? std::to_string(m_sample) : "";
    if (key == DETAIL_REVISION)
      return m_revision ? std::to_string(m_revision) : "";
    if (!Valid(key))
      return {};
    const auto it = m_named.find(key);
    return it != m_named.end() && now < it->second ? "1" : "";
  }

  void Clear()
  {
    Invalidate();
    m_request.reset();
    m_profile = {};
    m_named.clear();
    m_sample = m_revision = 0;
    m_epoch.store(Next(), std::memory_order_release);
  }

  uint64_t Epoch() const { return m_epoch.load(std::memory_order_acquire); }

  //! A reader can compare the revision before and after reading the detail
  //! fields. A cleared or replaced Home cannot finish an older publication.
  uint64_t Begin()
  {
    m_sample = m_revision = 0;
    m_profile = {};
    return Epoch();
  }

  //! Output and Dolby Vision properties have their own clock. A change
  //! interrupts a check sample, but leaves the detail revision alone.
  uint64_t Pause()
  {
    if (!m_sample)
      return 0;
    m_sample = 0;
    return Epoch();
  }

  //! A completed sample is useful even for audio and before a video
  //! settles. Only settled video details get a revision.
  uint64_t Finish(uint64_t epoch, bool settled, const PresentedProfile* profile = nullptr)
  {
    if (epoch == Epoch())
    {
      m_sample = Next();
      if (settled)
        m_revision = m_sample;
      m_profile = {};
      if (settled && profile && profile->read.decision && !m_request.expired())
      {
        m_profile = *profile;
        m_profile.reader = m_request;
        m_profile.revision = m_revision;
      }
      return m_sample;
    }
    return 0;
  }

  //! Exclude all publications preceding a local grant, including another reader's.
  static uint64_t BeforeNextSample() { return Next(); }

  //! A new reader cannot inherit a sample from its predecessor.
  PresentedProfile Presented(uint64_t revision) const
  {
    if (!revision || revision != m_sample || revision != m_revision ||
        revision != m_profile.revision || m_profile.reader.expired())
      return {};
    return m_profile;
  }

private:
  static uint64_t Next()
  {
    static std::atomic<uint64_t> serial{0};
    return serial.fetch_add(1, std::memory_order_relaxed) + 1;
  }

  static bool Valid(std::string_view key)
  {
    if (!key.starts_with(DETAIL_PREFIX))
      return false;
    key.remove_prefix(DETAIL_PREFIX.size());
    return !key.empty() && key.size() <= MAX_NAME &&
           key.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789._-") == std::string_view::npos;
  }

  void Invalidate()
  {
    if (const auto request = m_request.lock())
      request->valid = false;
  }

  void Expire(Time now)
  {
    std::erase_if(m_named, [now](const auto& entry) { return entry.second <= now; });
  }

  const std::shared_ptr<const ScopedRequest> m_lifetime{std::make_shared<const ScopedRequest>()};
  std::weak_ptr<const ScopedRequest> m_request;
  std::map<std::string, Time> m_named;
  std::atomic<uint64_t> m_epoch{Next()};
  PresentedProfile m_profile;
  uint64_t m_revision{0};
  uint64_t m_sample{0};
};

//! What of the player information is published at a frame: its values (the hades.out.*,
//! hades.audio.*, hades.video.*, hades.play.* and hades.sum.* properties of the Home window), the
//! readings of the GPU that draws (hades.sys.gpu*, which a thread of their own reads from the card),
//! and the light that a value which has just changed gets on the page
struct Publishing
{
  bool values{false};
  bool gpuReadings{false};
  bool flash{false};
};

/*!
 * \brief What is published: everything while the page of the player information is shown; the
 *        values only while "Check this setup" plays one of its clips and reads what the page would
 *        say of it (the GPU is not read for it, and nothing is lit); nothing otherwise
 */
inline Publishing PublishingFor(bool pageShown, bool checkRunning)
{
  return {pageShown || checkRunning, pageShown, pageShown};
}

/*!
 * \brief A flag that is looked at no more often than every PERIOD, what was read being given back
 *        until then: for a property that an add-on sets on a window, read from the thread that draws
 *        at every frame
 */
class CPolledFlag
{
public:
  using Clock = std::chrono::steady_clock;
  static constexpr std::chrono::milliseconds PERIOD{500};

  //! Last observed value, without polling the window again.
  bool Value() const { return m_value; }

  //! \param read looks at the flag: at the first call, and then once PERIOD has passed since it
  //!        last did
  template<typename Read>
  bool Get(Clock::time_point now, Read&& read)
  {
    if (!m_read || now - m_readTime >= PERIOD)
    {
      m_value = read();
      m_read = true;
      m_readTime = now;
    }
    return m_value;
  }

private:
  bool m_read{false};
  bool m_value{false};
  Clock::time_point m_readTime{};
};

} // namespace KODI::UTILS::PLAYERINFO
