/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DoviL1Graph.h"

#include "DoviRpuL1.h"
#include "FileItem.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "jobs/JobManager.h"
#include "messaging/ApplicationMessenger.h"
#include "pictures/Picture.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/Crc32.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <thread>
#include <utility>

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

extern "C"
{
#include <libavformat/avformat.h>
#include <libavutil/mem.h>
}

namespace KODI::DOVI
{
namespace
{
constexpr const char* SETTING = "videoplayer.hadesbrightnessgraph";
// (twice what the player information gives it, 1024x132 of 1080p: sharp on a display of 2160p too)
constexpr int WIDTH = 2048;
constexpr int HEIGHT = 264;
constexpr size_t IO_BUFFER = 1 << 20;
//! packets of the file's HEVC streams read without finding an RPU, after which it is not Dolby Vision
constexpr int PACKETS_WITHOUT_RPU = 2000;
//! the version of the image of a film measured to its end (the same name each time it is shown)
constexpr int FINAL = -1;

std::mutex g_lock; // the reader below, from the application's thread
std::thread g_reader;
std::atomic<bool> g_abort{false};
std::atomic<unsigned int> g_generation{
    0}; // each file started: what a reader still publishing is checked against
// Hades: the film is measured whole, or was; else it is drawn as it has played
std::atomic<bool> g_whole{false};
std::atomic<bool> g_drawing{false}; // an image of it is being made
std::mutex g_seenLock; // the name of the last one, which goes when the film stops
std::string g_seenImage;
int g_seenVersion{0};

std::string CacheFolder()
{
  return "special://profile/hades/brightness/";
}

//! What a property of the home window is set to, on the application's thread
void SetHomeProperty(const std::string& key, const std::string& value)
{
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_EXECUTE_BUILT_IN, -1, -1, nullptr,
                                             "SetProperty(" + key + "," + value + ",home)");
}

void ClearProperties()
{
  for (const char* key : {"hades.l1graph", "hades.l1graph.progress", "hades.l1graph.peak",
                          "hades.l1graph.mean", "hades.l1graph.duration"})
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_EXECUTE_BUILT_IN, -1, -1, nullptr,
                                               std::string("ClearProperty(") + key + ",home)");
}

//! The figures of a series, for its rows
void SetFigures(const L1Series& s, double duration)
{
  SetHomeProperty("hades.l1graph.peak", std::to_string(std::lround(PqToNits(s.peakPq))));
  SetHomeProperty("hades.l1graph.mean",
                  std::to_string(std::lround(PqToNits(static_cast<unsigned int>(s.meanAvgPq)))));
  SetHomeProperty("hades.l1graph.duration", std::to_string(std::lround(duration)));
}

//! The image of the series written (a new name each time, so that the interface does not keep an older one
//! from its texture cache) and the properties set; false if another file started meanwhile
bool Publish(const std::string& key,
             unsigned int generation,
             int version,
             int lastPartial,
             const L1Series& series,
             double duration,
             int progress)
{
  if (g_generation != generation)
    return false;
  L1Series s = series;
  CL1Graph::Finish(s);
  const std::vector<uint8_t> px = CL1Graph::Draw(s, duration, WIDTH, HEIGHT);
  const std::string image =
      version == FINAL
          ? StringUtils::Format("special://temp/hades-brightness-{}-final.png", key)
          : StringUtils::Format("special://temp/hades-brightness-{}-{}.png", key, version);
  if (!CPicture::CreateThumbnailFromSurface(px.data(), WIDTH, HEIGHT, WIDTH * 4, image))
    return false;
  // (the image before this one: no longer shown)
  if (lastPartial >= 0)
    XFILE::CFile::Delete(
        StringUtils::Format("special://temp/hades-brightness-{}-{}.png", key, lastPartial));
  if (g_generation != generation)
    return false;
  SetHomeProperty("hades.l1graph.progress", std::to_string(progress));
  SetFigures(s, duration);
  SetHomeProperty("hades.l1graph", image);
  return true;
}

struct Source
{
  int fd = -1;
  int64_t size = 0;
  int64_t pos = 0;
  int64_t released = 0; // read and dropped from the page cache up to here
  double rateCap = 0.0; // bytes a second
  std::chrono::steady_clock::time_point start;
  int64_t readTotal = 0;
};

int ReadPacket(void* opaque, uint8_t* buf, int size)
{
  auto* s = static_cast<Source*>(opaque);
  if (g_abort)
    return AVERROR_EXIT;
  // no faster than the cap: a sleep in steps short enough to stop at once
  while (s->rateCap > 0.0)
  {
    const double elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - s->start).count();
    const double ahead = static_cast<double>(s->readTotal) / s->rateCap - elapsed;
    if (ahead <= 0.0)
      break;
    std::this_thread::sleep_for(
        std::chrono::milliseconds(std::min(50, static_cast<int>(ahead * 1000) + 1)));
    if (g_abort)
      return AVERROR_EXIT;
  }
  const ssize_t n = pread(s->fd, buf, static_cast<size_t>(size), s->pos);
  if (n < 0)
    return AVERROR(errno);
  if (n == 0)
    return AVERROR_EOF;
  s->pos += n;
  s->readTotal += n;
  // what was read leaves the page cache: the film the player reads keeps its own
  if (s->pos - s->released >= static_cast<int64_t>(16 * IO_BUFFER))
  {
    posix_fadvise(s->fd, s->released, s->pos - s->released, POSIX_FADV_DONTNEED);
    s->released = s->pos;
  }
  return static_cast<int>(n);
}

int64_t Seek(void* opaque, int64_t offset, int whence)
{
  auto* s = static_cast<Source*>(opaque);
  switch (whence & ~AVSEEK_FORCE)
  {
    case AVSEEK_SIZE:
      return s->size;
    case SEEK_SET:
      s->pos = offset;
      break;
    case SEEK_CUR:
      s->pos += offset;
      break;
    case SEEK_END:
      s->pos = s->size + offset;
      break;
    default:
      return -1;
  }
  return s->pos;
}

int LengthSize(const AVCodecParameters* p)
{
  if (p->extradata_size > 22 && p->extradata[0] == 1)
    return (p->extradata[21] & 3) + 1;
  return 0;
}

void Read(std::string path, std::string key, std::string cacheFile, unsigned int generation)
{
  // the lowest priority there is, for the processor and for the disk
  const pid_t tid = static_cast<pid_t>(syscall(SYS_gettid));
  setpriority(PRIO_PROCESS, static_cast<id_t>(tid), 19);
  constexpr int IOPRIO_WHO_PROCESS = 1;
  constexpr int IOPRIO_CLASS_IDLE = 3;
  syscall(SYS_ioprio_set, IOPRIO_WHO_PROCESS, tid, IOPRIO_CLASS_IDLE << 13);

  Source src;
  src.fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (src.fd < 0)
  {
    g_whole = false;
    return;
  }
  struct stat st;
  if (fstat(src.fd, &st) != 0)
  {
    close(src.fd);
    return;
  }
  src.size = st.st_size;
  posix_fadvise(src.fd, 0, 0, POSIX_FADV_SEQUENTIAL);

  auto* buffer = static_cast<uint8_t*>(av_malloc(IO_BUFFER));
  AVIOContext* io =
      buffer ? avio_alloc_context(buffer, IO_BUFFER, 0, &src, ReadPacket, nullptr, Seek) : nullptr;
  AVFormatContext* fc = io ? avformat_alloc_context() : nullptr;
  if (!fc)
  {
    if (io)
      av_freep(&io->buffer);
    avio_context_free(&io);
    if (!io && buffer)
      av_free(buffer);
    close(src.fd);
    return;
  }
  fc->pb = io;
  fc->flags |= AVFMT_FLAG_CUSTOM_IO;
  const auto started = std::chrono::steady_clock::now();
  src.start = started;
  bool ok = avformat_open_input(&fc, nullptr, nullptr, nullptr) == 0;
  double duration = 0.0;
  if (ok)
  {
    for (unsigned int i = 0; i < fc->nb_streams; ++i)
    {
      const AVCodecParameters* p = fc->streams[i]->codecpar;
      if (p->codec_type != AVMEDIA_TYPE_VIDEO || p->codec_id != AV_CODEC_ID_HEVC)
        fc->streams[i]->discard = AVDISCARD_ALL;
    }
    duration = fc->duration > 0 ? static_cast<double>(fc->duration) / AV_TIME_BASE : 0.0;
    // at most twelve times the film's own rate (the player's reading has the rest), and not under 40 MB/s
    const double ownRate = duration > 0.0 ? static_cast<double>(src.size) / duration : 0.0;
    src.rateCap = std::max(40e6, 12.0 * ownRate);
  }
  L1Series series;
  int stream = -1;
  int withoutRpu = 0;
  int version = 0;
  auto lastShown = std::chrono::steady_clock::now();
  AVPacket* pkt = ok ? av_packet_alloc() : nullptr;
  std::vector<std::pair<size_t, size_t>> nals;
  bool finished = false;
  bool notDolbyVision = false;
  int64_t startPts = AV_NOPTS_VALUE;
  while (pkt && !g_abort)
  {
    const int ret = av_read_frame(fc, pkt);
    if (ret == AVERROR_EOF)
    {
      finished = true;
      break;
    }
    if (ret < 0)
      break;
    const AVStream* st = fc->streams[pkt->stream_index];
    if ((stream < 0 || pkt->stream_index == stream) && st->codecpar->codec_id == AV_CODEC_ID_HEVC)
    {
      nals.clear();
      FindRpuNals(pkt->data, static_cast<size_t>(pkt->size), LengthSize(st->codecpar), nals);
      bool any = false;
      for (const auto& n : nals)
      {
        L1 l1;
        if (ReadL1FromHevcNal(pkt->data + n.first, n.second, l1) != RpuResult::L1_FOUND)
          continue;
        any = true;
        if (stream < 0)
          stream = pkt->stream_index;
        const int64_t pts = pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts;
        if (pts == AV_NOPTS_VALUE)
          break;
        const int64_t first = st->start_time != AV_NOPTS_VALUE ? st->start_time : 0;
        if (startPts == AV_NOPTS_VALUE)
          startPts = first;
        CL1Graph::Add(series, static_cast<double>(pts - startPts) * av_q2d(st->time_base), l1.maxPq,
                      l1.avgPq);
        break;
      }
      if (stream < 0 && !any && ++withoutRpu >= PACKETS_WITHOUT_RPU)
      {
        notDolbyVision = true;
        av_packet_unref(pkt);
        break;
      }
    }
    av_packet_unref(pkt);
    if (stream >= 0 && std::chrono::steady_clock::now() - lastShown > std::chrono::seconds(3))
    {
      lastShown = std::chrono::steady_clock::now();
      const int progress = src.size ? static_cast<int>(100.0 * src.pos / src.size) : 0;
      if (!Publish(key, generation, version, version - 1, series, duration, std::min(progress, 99)))
        break;
      ++version;
    }
  }
  const double secs =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  av_packet_free(&pkt);
  avformat_close_input(&fc);
  if (io)
    av_freep(&io->buffer);
  avio_context_free(&io);
  close(src.fd);

  if (notDolbyVision)
  {
    // (one whose Dolby Vision is made here, from HDR10+ or measured, has light to draw all the same)
    g_whole = false;
    CLog::Log(LOGDEBUG, "Brightness graph: {} has no Dolby Vision RPU in its first {} packets",
              CURL::GetRedacted(path), PACKETS_WITHOUT_RPU);
    return;
  }
  if (!finished || stream < 0)
  {
    if (stream >= 0)
      CLog::Log(LOGINFO, "Brightness graph: stopped after {:.1f} s, {:.0f} % of the file read",
                secs, src.size ? 100.0 * src.pos / src.size : 0.0);
    return;
  }
  CL1Graph::Finish(series);
  CLog::Log(LOGINFO,
            "Brightness graph: {} frames of level 1 metadata measured in {:.1f} s ({:.0f} MB at "
            "{:.0f} MB/s, the cap {:.0f} MB/s): the brightest frame {:.0f} nits, the mean light "
            "{:.1f} nits",
            series.frames, secs, src.size / 1e6, secs > 0 ? src.size / 1e6 / secs : 0.0,
            src.rateCap / 1e6, PqToNits(series.peakPq),
            PqToNits(static_cast<unsigned int>(series.meanAvgPq)));
  CUtil::CreateDirectoryEx(CacheFolder());
  XFILE::CFile out;
  const std::string data = CL1Graph::Serialize(series);
  if (out.OpenForWrite(cacheFile, true))
  {
    if (out.Write(data.data(), data.size()) != static_cast<ssize_t>(data.size()))
    {
      out.Close();
      XFILE::CFile::Delete(cacheFile);
    }
  }
  Publish(key, generation, FINAL, version - 1, series, duration, 100);
}

} // namespace

void CL1Graph::Started(const CFileItem& item)
{
  Stopped();
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!settings || !settings->GetBool(SETTING))
    return;
  const std::string path = item.GetDynPath();
  // only a file on a disk of this computer: reading a whole stream from the network competes with it
  if (!URIUtils::IsHD(path))
    return;
  const std::string local = CSpecialProtocol::TranslatePath(path);
  struct stat st;
  if (stat(local.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
    return;
  const uint32_t crc = Crc32::Compute(local);
  const std::string key =
      StringUtils::Format("{:08x}-{:x}-{:x}", crc, static_cast<uint64_t>(st.st_size),
                          static_cast<uint64_t>(st.st_mtime));
  const std::string cacheFile = CacheFolder() + key + ".l1";
  const unsigned int generation = ++g_generation;

  // measured before: shown at once
  if (XFILE::CFile::Exists(cacheFile))
  {
    std::vector<uint8_t> data;
    L1Series series;
    if (XFILE::CFile().LoadFile(cacheFile, data) > 0 &&
        Deserialize(std::string(data.begin(), data.end()), series))
    {
      g_whole = true;
      Publish(key, generation, FINAL, -1, series, static_cast<double>(series.buckets.size()), 100);
      return;
    }
  }
  std::unique_lock lock(g_lock);
  g_abort = false;
  g_whole = true;
  g_reader = std::thread(Read, local, key, cacheFile, generation);
}

void CL1Graph::Stopped()
{
  std::unique_lock lock(g_lock);
  ++g_generation;
  g_abort = true;
  if (g_reader.joinable())
    g_reader.join();
  g_abort = false;
  g_whole = false;
  {
    std::unique_lock seen(g_seenLock);
    if (!g_seenImage.empty())
      XFILE::CFile::Delete(std::exchange(g_seenImage, {}));
  }
  ClearProperties();
}

void CL1Graph::ShowSeen(const L1Series& seen, double duration)
{
  if (g_whole || g_drawing.exchange(true))
    return;
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!settings || !settings->GetBool(SETTING))
  {
    g_drawing = false;
    return;
  }
  CServiceBroker::GetJobManager()->Submit(
      [series = seen, duration, generation = g_generation.load()]() mutable
      {
        Finish(series);
        const std::vector<uint8_t> px = Draw(series, duration, WIDTH, HEIGHT);
        std::unique_lock lock(g_seenLock);
        const std::string image =
            StringUtils::Format("special://temp/hades-brightness-seen-{}.png", ++g_seenVersion);
        // (the film may have stopped, or another begun, since this was asked)
        if (g_generation == generation &&
            CPicture::CreateThumbnailFromSurface(px.data(), WIDTH, HEIGHT, WIDTH * 4, image))
        {
          if (!g_seenImage.empty())
            XFILE::CFile::Delete(g_seenImage);
          g_seenImage = image;
          SetFigures(series, duration);
          SetHomeProperty("hades.l1graph", image);
        }
        lock.unlock();
        g_drawing = false;
      });
}

} // namespace KODI::DOVI
