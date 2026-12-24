/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DiscPipFile.h"

#include "DVDInputStreams/DVDInputStream.h"
#include "utils/log.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <span>
#include <tuple>
#include <utility>

extern "C"
{
#include <libavcodec/avcodec.h>
}

using namespace std::chrono_literals;
using namespace KODI::BLURAYPIP;
using namespace KODI::DISCPIP;

namespace
{
//! It reads until this much ahead of what is asked for, and then no more until it is down to that
constexpr double AHEAD{6.0 * DVD_TIME_BASE};
constexpr double AGAIN{3.0 * DVD_TIME_BASE};
//! From this much on it can begin to be shown
constexpr double ENOUGH{0.5 * DVD_TIME_BASE};
constexpr size_t MOST_BYTES{32 * 1024 * 1024};
//! What a Blu-ray encrypts, and is read, at a time
constexpr size_t UNIT{6144};
//! A stream of a segment that is this much past its end tells that all of them are
constexpr double PAST{1.0 * DVD_TIME_BASE};

double FromPlaylistTime(int64_t time)
{
  return static_cast<double>(time) * DVD_TIME_BASE / 45000.0;
}

AVCodecID CodecOf(uint8_t coding)
{
  switch (coding)
  {
    case 0x01:
    case 0x02:
      return AV_CODEC_ID_MPEG2VIDEO;
    case 0x1B:
      return AV_CODEC_ID_H264;
    case 0x24:
      return AV_CODEC_ID_HEVC;
    case 0xEA:
      return AV_CODEC_ID_VC1;
    case 0x81:
      return AV_CODEC_ID_AC3;
    case 0x84:
    case 0xA1:
      return AV_CODEC_ID_EAC3;
    case 0x82:
    case 0x85:
    case 0x86:
    case 0xA2:
      return AV_CODEC_ID_DTS;
    case 0x90:
      return AV_CODEC_ID_HDMV_PGS_SUBTITLE;
    default:
      return AV_CODEC_ID_NONE;
  }
}

//! The size of a picture, as the playlist says it
std::pair<int, int> SizeOf(uint8_t format)
{
  switch (format >> 4)
  {
    case 1: // 480i
    case 3: // 480p
      return {720, 480};
    case 2: // 576i
    case 7: // 576p
      return {720, 576};
    case 5:
      return {1280, 720};
    case 4: // 1080i
    case 6: // 1080p
      return {1920, 1080};
    default:
      return {0, 0};
  }
}
} // unnamed namespace

void CDiscPipFile::FreeParser::operator()(AVCodecParserContext* parser) const
{
  av_parser_close(parser);
}

CDiscPipFile::CDiscPipFile(Disc disc,
                           std::vector<Segment> segments,
                           bool repeat,
                           std::vector<Stream> streams)
  : CThread("DiscPipFile"),
    m_disc(std::move(disc)),
    m_segments(std::move(segments)),
    m_repeat(repeat)
{
  for (const Stream& stream : streams)
  {
    m_readers.emplace_back();
    m_readers.back().stream = stream;
  }
}

CDiscPipFile::~CDiscPipFile()
{
  m_bStop = true;
  m_wake.Set();
  StopThread(true);
}

void CDiscPipFile::Begin(double from)
{
  {
    std::unique_lock lock(m_section);
    m_parts.clear();
    m_bytes = 0;
    m_from = m_wanted = m_read = from;
    m_over = false;
    ++m_begins;
  }
  if (!IsRunning())
    Create();
  m_wake.Set();
}

bool CDiscPipFile::Take(double until, Part& part)
{
  std::unique_lock lock(m_section);
  if (until > m_wanted)
  {
    m_wanted = until;
    if (m_read < m_wanted + AGAIN)
      m_wake.Set();
  }
  if (m_parts.empty() || m_parts.front().time > until)
    return false;
  part = std::move(m_parts.front());
  m_parts.pop_front();
  m_bytes -= static_cast<size_t>(std::max(part.data->iSize, 0));
  return true;
}

bool CDiscPipFile::Ready() const
{
  std::unique_lock lock(m_section);
  return m_over || m_read >= m_from + ENOUGH;
}

bool CDiscPipFile::Over() const
{
  std::unique_lock lock(m_section);
  return m_over && m_parts.empty();
}

void CDiscPipFile::Process()
{
  SetPriority(ThreadPriority::BELOW_NORMAL);
  while (!m_bStop)
  {
    double from;
    {
      std::unique_lock lock(m_section);
      from = m_from;
      const unsigned int begins{m_begins};
      if (begins == m_begun)
      {
        lock.unlock();
        m_wake.Wait(1000ms);
        continue;
      }
      m_begun = begins;
    }
    ReadFrom(from);
    std::unique_lock lock(m_section);
    if (Goes())
      m_over = true;
  }
  m_input.reset();
}

void CDiscPipFile::ReadFrom(double from)
{
  int64_t time{std::llround(from * 45000.0 / DVD_TIME_BASE)};
  const int64_t length{m_segments.empty() ? 0 : m_segments.back().End()};
  int64_t rounds{0};
  if (m_repeat && length > 0 && time > 0)
  {
    rounds = time / length;
    time %= length;
  }
  m_filling = true;
  for (;; ++rounds)
  {
    const uint64_t before{m_given};
    bool tried{false};
    bool read{false};
    for (const Segment& segment : m_segments)
    {
      if (!Goes())
        return;
      if (segment.End() <= time)
        continue;
      const uint32_t since{static_cast<uint32_t>(std::max<int64_t>(time - segment.at, 0))};
      const double at{FromPlaylistTime(segment.at + rounds * length)};
      tried = true;
      read |= ReadSegment({&segment, at, at + FromPlaylistTime(since)}, segment.in + since);
    }
    if (tried && !read && Goes())
      m_failed = true;
    // (nothing in all of it: it is not read again and again)
    if (!m_repeat || length <= 0 || (m_given == before && time == 0))
      return;
    time = 0;
  }
}

bool CDiscPipFile::Open(const std::string& clip)
{
  if (m_input && m_clip == clip)
    return true;
  m_input.reset();
  m_clip = clip;
  m_index = CIndex::Parse(m_disc.index(clip));
  m_input = m_disc.open(clip);
  CLog::Log(m_input ? LOGINFO : LOGERROR, "CDiscPipFile: the clip {} of the commentary {}", clip,
            m_input ? "is read beside the film" : "cannot be opened");
  return m_input != nullptr;
}

void CDiscPipFile::Prepare(Reader& reader)
{
  const AVCodecID codec{CodecOf(reader.stream.coding)};
  reader.past = false;
  reader.next.reset();
  reader.parser.reset();
  if (reader.stream.type == StreamType::SUBTITLE)
    return;
  // (a parser keeps what it was given last: a new one for each segment)
  reader.parser.reset(av_parser_init(codec));
  reader.context.reset(avcodec_alloc_context3(nullptr));
  if (reader.context)
    reader.context->codec_id = codec;
}

bool CDiscPipFile::ReadSegment(const Current& current, uint32_t from)
{
  if (!Open(current.segment->clip))
    return false;
  const int64_t place{m_index.Find(m_readers.front().stream.pid, from)};
  if (m_input->Seek(place, SEEK_SET) < 0)
  {
    CLog::Log(LOGERROR, "CDiscPipFile: the clip {} cannot be read from {}", m_clip, place);
    return false;
  }
  CLog::Log(LOGDEBUG, "CDiscPipFile: from {:.3f} s, the clip {} from {:.3f} s (byte {})",
            current.wanted / DVD_TIME_BASE, m_clip, from / 45000.0, place);

  std::vector<uint16_t> pids;
  for (Reader& reader : m_readers)
  {
    Prepare(reader);
    pids.push_back(reader.stream.pid);
  }
  CUnits units{pids};
  const auto parse{[&](CUnits::Unit&& unit)
                   {
                     for (Reader& reader : m_readers)
                     {
                       if (reader.stream.pid == unit.pid)
                         Parse(reader, current, &unit);
                     }
                   }};
  std::vector<uint8_t> buffer(UNIT);
  bool any{false};
  while (WaitForRoom())
  {
    const int got{m_input->Read(buffer.data(), static_cast<int>(buffer.size()))};
    if (got <= 0)
      break;
    any = true;
    units.Read({buffer.data(), static_cast<size_t>(got)}, parse);
    if (std::ranges::all_of(m_readers, &Reader::past))
      break;
  }
  if (!Goes())
    return true;
  units.End(parse);
  for (Reader& reader : m_readers)
    Parse(reader, current, nullptr);
  // a stream that ends before the segment does (or subtitles, that say nothing for long) is not
  // waited for
  std::unique_lock lock(m_section);
  if (Goes())
    m_read = std::max(m_read,
                      current.at + FromPlaylistTime(current.segment->End() - current.segment->at));
  return any;
}

bool CDiscPipFile::WaitForRoom()
{
  while (Goes())
  {
    {
      std::unique_lock lock(m_section);
      if (m_bytes < MOST_BYTES && m_read < m_wanted + (m_filling ? AHEAD : AGAIN))
      {
        m_filling = true;
        return true;
      }
      m_filling = false;
    }
    m_wake.Wait(200ms);
  }
  return false;
}

void CDiscPipFile::Parse(Reader& reader, const Current& current, CUnits::Unit* unit)
{
  // the times of the stream, 33 bits of 1/90000 s, from the beginning of the segment
  const auto since{[&](const std::optional<int64_t>& time) -> int64_t
                   {
                     if (!time)
                       return AV_NOPTS_VALUE;
                     const int64_t in{static_cast<int64_t>(current.segment->in) * 2};
                     const int64_t ticks{(*time - in) & 0x1FFFFFFFF};
                     return ticks > 0xFFFFFFFF ? ticks - 0x200000000 : ticks;
                   }};
  const auto when{[&](int64_t ticks) -> std::optional<double>
                  {
                    if (ticks == AV_NOPTS_VALUE)
                      return std::nullopt;
                    return current.at + static_cast<double>(ticks) * DVD_TIME_BASE / 90000.0;
                  }};
  int64_t pts{unit ? since(unit->pts) : AV_NOPTS_VALUE};
  int64_t dts{unit && unit->dts ? since(unit->dts) : pts};
  if (dts != AV_NOPTS_VALUE)
  {
    const double end{current.at + FromPlaylistTime(current.segment->End() - current.segment->at)};
    if (*when(dts) >= end)
      reader.past = true;
    if (*when(dts) >= end + PAST)
      std::ranges::for_each(m_readers, [](Reader& other) { other.past = true; });
  }

  if (!reader.parser)
  {
    if (unit)
      Give(reader, current, unit->data.data(), unit->data.size(), when(pts), when(dts));
    return;
  }
  const auto take{[&](const uint8_t* data, int size)
                  {
                    uint8_t* out{nullptr};
                    int outSize{0};
                    // (with no position, -1, it does not find the times of its first one)
                    const int used{av_parser_parse2(reader.parser.get(), reader.context.get(), &out,
                                                    &outSize, data, size, pts, dts, 0)};
                    pts = dts = AV_NOPTS_VALUE;
                    if (outSize > 0)
                      Give(reader, current, out, static_cast<size_t>(outSize),
                           when(reader.parser->pts), when(reader.parser->dts));
                    return std::pair{used, outSize};
                  }};
  if (!unit)
  {
    take(nullptr, 0);
    return;
  }
  const int size{static_cast<int>(unit->data.size())};
  unit->data.resize(unit->data.size() + AV_INPUT_BUFFER_PADDING_SIZE);
  for (int at = 0; at < size;)
  {
    const auto [used, given]{take(unit->data.data() + at, size - at)};
    if (used <= 0 && given <= 0)
      break;
    at += std::max(used, 0);
  }
}

void CDiscPipFile::Give(Reader& reader,
                        const Current& current,
                        const uint8_t* data,
                        size_t size,
                        std::optional<double> pts,
                        std::optional<double> dts)
{
  const AVCodecID codec{CodecOf(reader.stream.coding)};
  const StreamType type{reader.stream.type};
  const double end{current.at + FromPlaylistTime(current.segment->End() - current.segment->at)};
  if (type == StreamType::AUDIO)
  {
    // a unit may have several frames, and only the first one its time
    if (!pts)
      pts = reader.next;
    if (!pts)
      return;
    dts = pts;
    const int rate{reader.context->sample_rate};
    const double length{rate > 0 ? reader.parser->duration * double{DVD_TIME_BASE} / rate : 0.0};
    reader.next = *pts + length;
    if (*pts + length <= current.wanted || *pts >= end)
      return;
  }
  // (a picture after the end is given where it is decoded before it: others may need it)
  else if (!pts || (type == StreamType::VIDEO ? dts.value_or(*pts) : *pts) >= end)
    return;

  if (!reader.hints)
  {
    auto hints{std::make_shared<CDVDStreamInfo>()};
    hints->codec = codec;
    hints->type = type;
    std::tie(hints->width, hints->height) = SizeOf(reader.stream.format);
    if (codec == AV_CODEC_ID_VC1)
    {
      const std::vector<uint8_t> headers{HeadersOfVc1({data, size})};
      if (headers.empty())
        return;
      hints->extradata = FFmpegExtraData(headers.data(), headers.size());
    }
    reader.hints = std::move(hints);
  }

  Part part;
  part.data.reset(CDVDDemuxUtils::AllocateDemuxPacket(static_cast<int>(size)));
  if (!part.data)
    return;
  std::memcpy(part.data->pData, data, size);
  part.data->iSize = static_cast<int>(size);
  part.data->pts = *pts;
  part.data->dts = dts.value_or(DVD_NOPTS_VALUE);
  part.hints = reader.hints;
  part.pid = reader.stream.pid;
  part.time = dts.value_or(*pts);
  part.from = current.at;
  part.to = end;
  part.clip = FromPlaylistTime(current.segment->in);

  std::unique_lock lock(m_section);
  if (!Goes())
    return;
  ++m_given;
  m_bytes += size;
  m_read = std::max(m_read, part.time);
  m_parts.push_back(std::move(part));
}
