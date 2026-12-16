/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/DVDDemuxers/Mpeg2SoftTelecine.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <utility>
#include <vector>

/*!
 * \file DiscSoftTelecine.h
 * \brief (Hades) Soft telecine of a DVD title, read from its first video before it is played
 *
 * A disc cannot be read ahead from the demuxer: its navigation (menus, stills, a change of title
 * set) runs inside the reads of the player. The titles are therefore read by a navigator of their
 * own, on a copy of the disc that nothing else uses (CDiscSoftTelecineScan), which plays each title
 * from its start, takes the video of the program stream and gives its picture headers to
 * KODI::MPEG2::CSoftTelecineDetector, with no decoding. The player's navigator only asks, when a
 * title starts, what was found for it.
 *
 * Nothing here depends on Kodi or on a library: the navigator is a template parameter, so that the
 * same file is tested outside of Kodi against libdvdnav and authored discs.
 */

namespace KODI::DISC
{
/*!
 * \brief The video elementary stream of the DVD sectors that are added
 *
 * A sector of a DVD is 2048 bytes: a pack header, and packets (a system header, the navigation
 * packet, audio, subpictures, video). The payload of the packets of the video stream (0xE0 to
 * 0xEF, the first one seen) is kept, in the order it comes in.
 */
class CVideoCollector
{
public:
  void AddSector(const uint8_t* s, size_t size)
  {
    size_t i = 0;
    if (size < 14 || s[0] != 0 || s[1] != 0 || s[2] != 1 || s[3] != 0xBA)
      return;
    i = 14 + (s[13] & 7); // pack header (MPEG-2: 14 bytes and the stuffing)
    while (i + 6 <= size)
    {
      if (s[i] != 0 || s[i + 1] != 0 || s[i + 2] != 1)
        return;
      const uint8_t id = s[i + 3];
      const size_t length = (static_cast<size_t>(s[i + 4]) << 8) | s[i + 5];
      const size_t end = std::min(size, i + 6 + length);
      if (id >= 0xE0 && id <= 0xEF && (m_id == 0 || m_id == id) && i + 9 <= end)
      {
        m_id = id;
        const size_t payload = i + 9 + s[i + 8];
        if (payload < end)
          m_video.insert(m_video.end(), s + payload, s + end);
      }
      i = i + 6 + length;
    }
  }

  const std::vector<uint8_t>& Video() const { return m_video; }

private:
  std::vector<uint8_t> m_video;
  uint8_t m_id = 0;
};

//! \brief What was found of a title
struct TitleResult
{
  //! what the title is: its points by majority, else its start (MPEG2::MajorityOf())
  MPEG2::CSoftTelecineDetector::Verdict verdict = MPEG2::CSoftTelecineDetector::Verdict::UNKNOWN;
  //! what its start says
  MPEG2::CSoftTelecineDetector::Verdict start = MPEG2::CSoftTelecineDetector::Verdict::UNKNOWN;
  //! what the points further on say (MPEG2::SAMPLE_POINTS), where they were read
  std::vector<MPEG2::CSoftTelecineDetector::Verdict> points;
  size_t pictures = 0; //!< pictures that were read at its start
  size_t videoBytes = 0; //!< bytes of video read in all
  bool outOfBudget = false; //!< stopped by a limit, with no verdict
};

//! \brief What the picture headers of a stretch of video say
inline MPEG2::CSoftTelecineDetector::Verdict VerdictOfVideo(const std::vector<uint8_t>& video,
                                                            size_t* pictures = nullptr)
{
  MPEG2::CSoftTelecineDetector detector;
  bool progressiveSequence = false;
  std::vector<MPEG2::PictureFlags> found;
  MPEG2::ParsePictures(video.data(), video.size(), progressiveSequence, found);
  // Only the groups of pictures that are complete count: the end of what was read is in the middle
  // of
  // one, whose last pictures (in display order) are not there, and which would look like a break
  // in the cadence.
  MPEG2::CSoftTelecineDetector::Verdict verdict = detector.GetVerdict();
  for (const MPEG2::PictureFlags& p : found)
    verdict = detector.Add(p);
  if (pictures)
    *pictures = detector.Count();
  return verdict;
}

/*!
 * \brief Reads a title with a navigator and tells whether its video is soft telecine: its start,
 *        and points further on (MPEG2::SAMPLE_POINTS), so that a title whose start is not what the
 *        rest is (a logo or an intro in video before the film) is told by what most of it is
 *        (MPEG2::MajorityOf())
 *
 * \tparam Nav needs: `bool Play(int title)`; `Nav::Event Next(const uint8_t*& data, int& size)`
 *         that returns Nav::Event::BLOCK for a sector (2048 bytes), STILL or WAIT for a still
 *         frame or a wait (they are skipped with `Skip()`), STOP or ERROR to end, and anything
 *         else for an event that does not matter; `void Skip()`; `bool Seek(double part)` to a
 *         part of the title (0 its start, 1 its end), false where it cannot.
 * \param stop called often: true to give up (the disc is closed)
 */
template<class Nav, class Stop>
TitleResult ScanTitle(Nav& nav, int title, Stop&& stop)
{
  static constexpr size_t MAX_VIDEO_BYTES = 3 * 1024 * 1024; //!< of video read at the start
  static constexpr size_t MAX_POINT_BYTES = 2 * 1024 * 1024; //!< ... at each point further on
  static constexpr size_t CHECK_EVERY = 256 * 1024;
  static constexpr unsigned MAX_EVENTS = 4000; //!< that are not sectors (a menu that never ends)
  static constexpr auto MAX_TIME = std::chrono::seconds(4); //!< for the start, and for each point
  using Verdict = MPEG2::CSoftTelecineDetector::Verdict;

  TitleResult result;
  if (!nav.Play(title))
    return result;

  // reads the video from where the navigator is until `told` gives a verdict, the title ends or a
  // limit is reached (false)
  const auto read = [&nav, &stop](CVideoCollector& collector, size_t maxBytes, const auto& told)
  {
    const auto begin = std::chrono::steady_clock::now();
    size_t checked = 0;
    unsigned events = 0;
    for (;;)
    {
      if (stop() || std::chrono::steady_clock::now() - begin > MAX_TIME ||
          collector.Video().size() >= maxBytes || events > MAX_EVENTS)
        return false;
      const uint8_t* data = nullptr;
      int size = 0;
      const auto ev = nav.Next(data, size);
      if (ev == Nav::Event::BLOCK)
      {
        collector.AddSector(data, static_cast<size_t>(size));
        if (collector.Video().size() >= checked + CHECK_EVERY)
        {
          checked = collector.Video().size();
          if (told(collector.Video()) != Verdict::UNKNOWN)
            return true;
        }
      }
      else if (ev == Nav::Event::STOP || ev == Nav::Event::ERROR)
        return true;
      else
      {
        ++events;
        if (ev == Nav::Event::STILL || ev == Nav::Event::WAIT)
          nav.Skip();
      }
    }
  };

  CVideoCollector start;
  result.outOfBudget = !read(start, MAX_VIDEO_BYTES,
                             [](const std::vector<uint8_t>& v) { return VerdictOfVideo(v); });
  result.videoBytes = start.Video().size();
  result.start = VerdictOfVideo(start.Video(), &result.pictures);
  if (result.start != Verdict::UNKNOWN)
    result.outOfBudget = false;

  for (const double point : MPEG2::SAMPLE_POINTS)
  {
    if (stop() || MPEG2::FirstPointAgrees(result.start, result.points))
      break;
    Verdict verdict = Verdict::UNKNOWN;
    if (nav.Seek(point))
    {
      // (from the first sequence header or group of pictures on: MPEG2::SampleVerdict())
      CVideoCollector at;
      int film = 0;
      read(at, MAX_POINT_BYTES,
           [&film](const std::vector<uint8_t>& v) { return MPEG2::SampleVerdict(v, 0, film); });
      result.videoBytes += at.Video().size();
      verdict = MPEG2::SampleVerdict(at.Video(), 0, film);
    }
    result.points.push_back(verdict);
  }
  result.verdict = MPEG2::MajorityOf(result.start, result.points);
  return result;
}

/*!
 * \brief The scans of the titles of discs whose thread runs, for Kodi to stop them when it closes
 *        (StopAllScans()), before it takes down what they read with (the clients of SMB and NFS,
 *        the loaded libraries, the log)
 *
 * A scan is in one of three places: it reads, it closes what it read with (finishing), or, where
 * Kodi gave it up in a read that did not come back in time, it is parked for good when it comes
 * back (Park()): from then on it touches nothing of Kodi, and the process ends with it parked.
 * Never freed, so that a parked scan touches nothing freed either.
 */
struct ScanRegistry
{
  std::mutex mutex;
  std::condition_variable changed;
  int running = 0; //!< scans whose thread runs and is not parked
  int finishing = 0; //!< ... of which closing what they read with
  std::atomic<bool> closing{false}; //!< Kodi closes: every scan stops, and none starts
  std::atomic<bool> abandoned{false}; //!< ... and the scans left were given up
};

inline ScanRegistry& Scans()
{
  static ScanRegistry* scans = new ScanRegistry;
  return *scans;
}

//! \brief Kodi closes (StopAllScans())
inline bool Closing()
{
  return Scans().closing.load();
}

//! \brief (a thread of a scan) Kodi gave the scan up: it stays here, touching nothing, until the
//!        process ends
[[noreturn]] inline void Park()
{
  for (;;)
    std::this_thread::sleep_for(std::chrono::hours(24));
}

//! \brief (a thread of a scan) where it comes back from what can block (a read, the opening of an
//!        image): parks if Kodi gave it up meanwhile
inline void ParkIfAbandoned()
{
  if (Scans().abandoned.load())
    Park();
}

//! (a thread of a scan) it counts as finishing (BeginFinish()), until it ends (RunDetached())
inline thread_local bool t_scanFinishing = false;

//! \brief (a thread of a scan) the scan is about to close what it read with: parks if Kodi gave it
//!        up, else counts as finishing (StopAllScans() waits a moment more for it)
inline void BeginFinish()
{
  ScanRegistry& scans = Scans();
  std::unique_lock lock(scans.mutex);
  if (scans.abandoned)
  {
    lock.unlock();
    Park();
  }
  if (!t_scanFinishing)
    ++scans.finishing;
  t_scanFinishing = true;
}

/*!
 * \brief (Kodi, closing) every scan stops (CScanResults::Stopped()) and none starts; the ones that
 *        run are waited for up to \a wait, and those closing what they read with then up to
 *        \a finishing more. Those still left are in a read that does not come back: they are given
 *        up and park when they come back (Park()).
 * \return the scans left (0: all ended); where none runs, at once
 */
inline int StopAllScans(std::chrono::milliseconds wait, std::chrono::milliseconds finishing)
{
  ScanRegistry& scans = Scans();
  std::unique_lock lock(scans.mutex);
  scans.closing = true;
  if (scans.running == 0)
    return 0;
  if (!scans.changed.wait_for(lock, wait, [&scans] { return scans.running == 0; }) &&
      scans.finishing > 0)
    scans.changed.wait_for(lock, finishing, [&scans] { return scans.finishing == 0; });
  if (scans.running > 0)
    scans.abandoned = true;
  return scans.running;
}

/*!
 * \brief What a scan of the titles of a disc found, shared by the thread that reads them and the
 *        player's navigator that asks
 *
 * The navigator can close at any time: Stop() returns at once, and the thread ends on its own
 * when what it is in returns (a read of a disc image over the network that does not come back is
 * not waited for). The thread owns what it reads with, and these results through a shared
 * pointer (RunDetached()): nothing of the closed navigator is touched.
 */
class CScanResults
{
public:
  enum class State
  {
    UNKNOWN, //!< not read, not readable, or not enough to tell
    FILM,
    NOT_FILM,
  };

  //! \brief (the thread) which titles will be read
  void Plan(const std::set<int>& titles)
  {
    std::lock_guard lock(m_mutex);
    m_plan = titles;
    m_planned = true;
    m_changed.notify_all();
  }
  //! \brief (the thread) what was found for a title
  void Set(int title, State state)
  {
    std::lock_guard lock(m_mutex);
    m_results[title] = state;
    m_changed.notify_all();
  }
  //! \brief (the thread) it ends: nothing more is to come
  void Finish()
  {
    std::lock_guard lock(m_mutex);
    m_planned = true;
    m_finished = true;
    m_changed.notify_all();
  }
  //! \brief (the owner) give up: the thread stops at its next look, and nobody waits for it
  void Stop()
  {
    m_stop = true;
    std::lock_guard lock(m_mutex);
    m_changed.notify_all();
  }
  //! \brief told to stop, by the owner or by Kodi closing (StopAllScans())
  bool Stopped() const { return m_stop.load() || Closing(); }
  bool Finished() const
  {
    std::lock_guard lock(m_mutex);
    return m_finished;
  }
  size_t Count() const
  {
    std::lock_guard lock(m_mutex);
    return m_results.size();
  }

  /*!
   * \brief (the owner) what was found for a title
   * \param wait how long to wait, at the most, if the title has not been read yet but will be
   */
  State Get(int title, std::chrono::milliseconds wait)
  {
    std::unique_lock lock(m_mutex);
    const auto known = [&] { return m_results.contains(title) || m_finished || m_stop; };
    const auto expected = [&] { return !m_planned || m_plan.contains(title); };
    if (!known() && expected() && wait.count() > 0)
      m_changed.wait_for(lock, wait,
                         [&] { return known() || (m_planned && !m_plan.contains(title)); });
    if (m_stop)
      return State::UNKNOWN;
    const auto it = m_results.find(title);
    return it == m_results.end() ? State::UNKNOWN : it->second;
  }

private:
  std::atomic<bool> m_stop{false};
  mutable std::mutex m_mutex;
  std::condition_variable m_changed;
  bool m_planned = false;
  bool m_finished = false;
  std::set<int> m_plan;
  std::map<int, State> m_results;
};

/*!
 * \brief Runs a scan on a thread of its own that nobody joins: \a job(results) reads, looks at
 *        CScanResults::Stopped() as often as it can, keeps what it needs, comes back from what can
 *        block through ParkIfAbandoned() and calls BeginFinish() before it closes what it read
 *        with; the results end finished whatever it did. The scan counts in ScanRegistry while it
 *        runs.
 * \return false where Kodi closes: no scan starts then
 */
template<class Job>
bool RunDetached(std::shared_ptr<CScanResults> results, Job job)
{
  ScanRegistry& scans = Scans();
  {
    std::lock_guard lock(scans.mutex);
    if (scans.closing)
      return false;
    ++scans.running;
  }
  std::thread(
      [results = std::move(results), job = std::move(job)]() mutable
      {
        job(*results);
        results->Finish();
        ScanRegistry& registry = Scans();
        std::lock_guard lock(registry.mutex);
        if (t_scanFinishing)
          --registry.finishing;
        t_scanFinishing = false;
        --registry.running;
        registry.changed.notify_all();
      })
      .detach();
  return true;
}
} // namespace KODI::DISC
