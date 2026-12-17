/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DiscSoftTelecineScan.h"

#include "DVDInputStreamFile.h"
#include "DiscSoftTelecine.h"
#include "DllDvdNav.h"
#include "cores/VideoPlayer/DVDDemuxers/FieldCadenceProbe.h"
#include "filesystem/IFileTypes.h"
#include "filesystem/SpecialProtocol.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <utility>
#include <vector>

#if defined(TARGET_POSIX)
#include <dlfcn.h>
#endif

namespace
{
using KODI::DISC::CScanResults;
using KODI::MPEG2::CSoftTelecineDetector;

constexpr uint64_t MIN_TITLE_TICKS = 120ULL * 90000ULL; // two minutes, in 90 kHz ticks
constexpr size_t MAX_TITLES = 12;

//! The image that the scan reads, with what tells it to stop
struct Image
{
  Image(const CFileItem& item, const CScanResults& scan)
    : file(item, XFILE::READ_TRUNCATED | XFILE::READ_BITRATE),
      results(scan)
  {
  }
  CDVDInputStreamFile file;
  const CScanResults& results;
};

// the reads of an image, as the player's navigator does them (its callbacks are private to it);
// once the scan is told to stop, no read more; and where Kodi, closing, gave the scan up while a
// read did not come back, the scan parks when it does (KODI::DISC::ParkIfAbandoned())
int cbSeek(void* stream, uint64_t pos)
{
  auto* image = static_cast<Image*>(stream);
  if (image->results.Stopped())
    return -1;
  const bool done = image->file.Seek(pos, SEEK_SET) >= 0;
  KODI::DISC::ParkIfAbandoned();
  return done ? 0 : -1;
}

int cbRead(void* stream, void* buffer, int count)
{
  auto* image = static_cast<Image*>(stream);
  int done = 0;
  while (done < count)
  {
    if (image->results.Stopped())
      return -1;
    const int r = image->file.Read(static_cast<uint8_t*>(buffer) + done, count - done);
    KODI::DISC::ParkIfAbandoned();
    if (r < 0)
      return r;
    if (r == 0)
      break;
    done += r;
  }
  return done;
}

// what libdvdnav's reads of the second navigator say goes to the log at debug level
#if DVDNAV_VERSION >= 60100
void cbLog(void* /*priv*/, dvdnav_logger_level_t /*level*/, const char* fmt, va_list va)
{
  if (KODI::DISC::Closing())
    return; // (the log goes away with Kodi)
  char text[512];
  vsnprintf(text, sizeof(text), fmt, va);
  CLog::Log(LOGDEBUG, "CDiscSoftTelecineScan: libdvdnav: {}", text);
}
#endif

//! The navigator that DiscSoftTelecine.h reads a title with
struct Nav
{
  enum class Event
  {
    BLOCK,
    STILL,
    WAIT,
    STOP,
    ERROR,
    OTHER,
  };

  DllDvdNav& dll;
  dvdnav_t* nav;
  uint8_t block[DVD_VIDEO_LB_LEN];

  bool Play(int title) { return dll.dvdnav_title_play(nav, title) == DVDNAV_STATUS_OK; }

  Event Next(const uint8_t*& data, int& size)
  {
    int32_t event = 0;
    int32_t length = 0;
    if (dll.dvdnav_get_next_block(nav, block, &event, &length) != DVDNAV_STATUS_OK)
      return Event::ERROR;
    data = block;
    size = length;
    switch (event)
    {
      case DVDNAV_BLOCK_OK:
        return Event::BLOCK;
      case DVDNAV_STILL_FRAME:
        return Event::STILL;
      case DVDNAV_WAIT:
        return Event::WAIT;
      case DVDNAV_STOP:
        return Event::ERROR;
      default:
        return Event::OTHER;
    }
  }

  void Skip()
  {
    dll.dvdnav_still_skip(nav);
    dll.dvdnav_wait_skip(nav);
  }

  //! To a part of the title that plays (0 its start, 1 its end), by its blocks
  bool Seek(double part)
  {
    uint32_t pos = 0;
    uint32_t len = 0;
    if (dll.dvdnav_get_position(nav, &pos, &len) != DVDNAV_STATUS_OK || len == 0)
      return false;
    return dll.dvdnav_sector_search(nav, static_cast<int64_t>(static_cast<double>(len) * part),
                                    SEEK_SET) == DVDNAV_STATUS_OK;
  }
};
} // namespace

CDiscSoftTelecineScan::CDiscSoftTelecineScan(const CFileItem& item,
                                             std::string path,
                                             bool image,
                                             bool fields)
  : m_item(item),
    m_path(std::move(path)),
    m_image(image),
    m_fields(fields),
    m_results(std::make_shared<KODI::DISC::CScanResults>())
{
}

CDiscSoftTelecineScan::~CDiscSoftTelecineScan()
{
  Stop();
}

void CDiscSoftTelecineScan::Start()
{
  if (m_started)
    return;
  m_started = true;
  if (!KODI::DISC::RunDetached(m_results,
                               [item = m_item, path = m_path, image = m_image,
                                fields = m_fields](CScanResults& results)
                               { Run(item, path, image, fields, results); }))
    m_results->Finish(); // (Kodi closes: nothing is read, nor waited for)
}

void CDiscSoftTelecineScan::Stop()
{
  m_results->Stop();
}

void CDiscSoftTelecineScan::StopAll()
{
  // (where no scan runs, a lock and nothing else: Kodi closes as fast as it did)
  const auto begin = std::chrono::steady_clock::now();
  const int left =
      KODI::DISC::StopAllScans(std::chrono::milliseconds(2000), std::chrono::milliseconds(1000));
  if (left > 0)
    CLog::Log(LOGWARNING,
              "CDiscSoftTelecineScan: {} scan(s) of the titles of a disc did not stop within {} "
              "ms, in a read of the disc that does not come back: left, and parked when it does "
              "(nothing of Kodi is touched then)",
              left,
              std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - begin)
                  .count());
}

void CDiscSoftTelecineScan::Run(const CFileItem& item,
                                const std::string& path,
                                bool isImage,
                                bool withFields,
                                CScanResults& results)
{
  using clock = std::chrono::steady_clock;
  const auto begin = clock::now();

  DllDvdNav dll;
  dvdnav_t* nav = nullptr;
  std::unique_ptr<Image> image;
  dvdnav_stream_cb callbacks{};
  callbacks.pf_read = cbRead;
  callbacks.pf_seek = cbSeek;

  // (where Kodi, closing, gave the scan up meanwhile, it parks here: nothing that it read with is
  // closed, KODI::DISC::BeginFinish(); and where it gave the scan up while it closed them, a close
  // that did not come back in time, it parks once they are: what is left to do then, the library
  // let go and the item it read freed, is Kodi's)
  const auto finish = [&]
  {
    KODI::DISC::BeginFinish();
    if (nav)
      dll.dvdnav_close(nav);
    if (image)
      image->file.Close();
    KODI::DISC::ParkIfAbandoned();
  };

  if (!dll.Load())
    return finish();
#if defined(TARGET_POSIX)
  // the library stays loaded until the process ends: Kodi, closing, unloads every library
  // (CSectionLoader::UnloadAll()), also one that a scan it gave up is in, in a read of libdvdread
  static std::once_flag pinned;
  std::call_once(pinned,
                 []
                 {
                   if (!dlopen(CSpecialProtocol::TranslatePath(DLL_PATH_LIBDVDNAV).c_str(),
                               RTLD_LAZY | RTLD_NOLOAD))
                     CLog::Log(LOGDEBUG, "CDiscSoftTelecineScan: libdvdnav is not kept loaded");
                 });
#endif
  if (isImage)
  {
    image = std::make_unique<Image>(item, results);
    if (results.Stopped() || !image->file.Open())
      return finish();
#if DVDNAV_VERSION >= 60100
    dvdnav_logger_cb logger;
    logger.pf_log = cbLog;
    if (dll.dvdnav_open_stream2(&nav, image.get(), &logger, &callbacks) != DVDNAV_STATUS_OK)
#else
    if (dll.dvdnav_open_stream(&nav, image.get(), &callbacks) != DVDNAV_STATUS_OK)
#endif
      return finish();
  }
  else
  {
#if DVDNAV_VERSION >= 60100
    dvdnav_logger_cb logger;
    logger.pf_log = cbLog;
    if (dll.dvdnav_open2(&nav, nullptr, &logger, path.c_str()) != DVDNAV_STATUS_OK)
#else
    if (dll.dvdnav_open(&nav, path.c_str()) != DVDNAV_STATUS_OK)
#endif
      return finish();
  }

  int32_t mask = 0;
  if (dll.dvdnav_get_disk_region_mask(nav, &mask) == DVDNAV_STATUS_ERR || mask == 0)
    mask = 0xff;
  dll.dvdnav_set_region_mask(nav, mask);
  dll.dvdnav_set_readahead_flag(nav, 0);

  int32_t count = 0;
  dll.dvdnav_get_number_of_titles(nav, &count);
  std::vector<std::pair<uint64_t, int>> titles; // duration, number
  for (int t = 1; t <= count && t <= 99 && !results.Stopped(); ++t)
  {
    uint64_t* times = nullptr;
    uint64_t duration = 0;
    dll.dvdnav_describe_title_chapters(nav, t, &times, &duration);
    free(times);
    if (duration >= MIN_TITLE_TICKS)
      titles.emplace_back(duration, t);
  }
  std::sort(titles.begin(), titles.end(), [](const auto& a, const auto& b) { return a > b; });
  if (titles.size() > MAX_TITLES)
    titles.resize(MAX_TITLES);
  std::set<int> plan;
  for (const auto& title : titles)
    plan.insert(title.second);
  results.Plan(plan);

  Nav reader{dll, nav, {}};
  size_t films = 0;
  size_t inFields = 0;
  // (Hades: a stretch of the video of a title, decoded for the cadence of its fields)
  const auto fields = [&results](const std::vector<uint8_t>& video)
  {
    KODI::DISC::FilmFields found;
    if (results.Stopped())
      return found;
    KODI::FIELDCADENCE::CProbe probe;
    probe.AddStretch(video);
    found.cadence = probe.Finish();
    probe.CodedRate(found.codedRate, found.codedScale);
    return found;
  };
  for (const auto& title : titles)
  {
    if (results.Stopped())
      break;
    const KODI::DISC::TitleResult r = KODI::DISC::ScanTitle(
        reader, title.second, [&results] { return results.Stopped(); }, fields, withFields);
    CScanResults::State state = CScanResults::State::UNKNOWN;
    if (r.verdict == CSoftTelecineDetector::Verdict::FILM)
      state = CScanResults::State::FILM;
    else if (r.verdict == CSoftTelecineDetector::Verdict::NOT_FILM)
      state = CScanResults::State::NOT_FILM;
    films += state == CScanResults::State::FILM;
    if (results.Stopped())
      break; // (the player is gone: what was read of this title is not told, nor logged)
    std::string points;
    for (const auto point : r.points)
      points += point == CSoftTelecineDetector::Verdict::FILM       ? " film"
                : point == CSoftTelecineDetector::Verdict::NOT_FILM ? " not-film"
                                                                    : " not-told";
    CLog::Log(LOGDEBUG,
              "CDiscSoftTelecineScan: title {} ({:.0f} s): {} (its start: {} after {} pictures; "
              "points further on:{}), {} bytes of video{}",
              title.second, static_cast<double>(title.first) / 90000.0,
              state == CScanResults::State::FILM       ? "soft telecine"
              : state == CScanResults::State::NOT_FILM ? "not soft telecine"
                                                       : "not told",
              r.start == CSoftTelecineDetector::Verdict::FILM       ? "film"
              : r.start == CSoftTelecineDetector::Verdict::NOT_FILM ? "not film"
                                                                    : "not told",
              r.pictures, points, r.videoBytes, r.outOfBudget ? " (a limit was reached)" : "");
    if (withFields && state != CScanResults::State::FILM)
    {
      std::string at;
      for (const auto point : r.fieldsPoints)
        at += std::string(" ") + KODI::FIELDCADENCE::NameOf(point) + ";";
      CLog::Log(LOGDEBUG,
                "CDiscSoftTelecineScan: title {}, its fields: {} (its start: {}; points further "
                "on:{} coded at {}/{})",
                title.second, KODI::FIELDCADENCE::NameOf(r.fields.cadence),
                KODI::FIELDCADENCE::NameOf(r.fieldsStart), at, r.fields.codedRate,
                r.fields.codedScale);
      inFields += r.fields.cadence != KODI::FIELDCADENCE::Cadence::UNKNOWN;
    }
    results.Set(title.second, state, r.fields);
  }
  if (!results.Stopped())
    CLog::Log(LOGINFO,
              "CDiscSoftTelecineScan: {} of the {} titles of two minutes or more read in {} ms: {} "
              "with soft telecine{}",
              results.Count(), titles.size(),
              std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - begin).count(),
              films,
              withFields ? StringUtils::Format(", {} films in the fields of interlaced video",
                                               inFields)
                         : std::string());
  finish();
}
