/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DiscPipWindow.h"

#include "DVDClock.h"
#include "DVDCodecs/Overlay/DVDOverlayPip.h"
#include "DVDOverlayContainer.h"
#include "utils/log.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/pixdesc.h>
}

using namespace std::chrono_literals;
using namespace KODI::BLURAYPIP;
using namespace KODI::DISCPIP;

namespace
{
//! A picture of the window is ready this long before its time. The pictures of the film take their
//! overlays when they are decoded, a few pictures before they are shown.
constexpr double LEAD{0.5 * DVD_TIME_BASE};
//! ... and the last ones, which wait for something to follow them, this long
constexpr double LAST_LEAD{0.45 * DVD_TIME_BASE};
//! What the window may hold in packets: more is a stream that no one takes
constexpr size_t MOST_BYTES{32 * 1024 * 1024};
constexpr AVRational CLOCK{1, DVD_TIME_BASE};

int64_t ToPlaylistTime(double time)
{
  return std::llround(time * 45000.0 / DVD_TIME_BASE);
}

double Now()
{
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
} // unnamed namespace

// ---------------------------------------------------------------------------------- CPictureFilter

bool CPictureFilter::Wanted(const AVFrame& picture)
{
  return (picture.flags & AV_FRAME_FLAG_INTERLACED) ||
         (picture.format != AV_PIX_FMT_YUV420P && picture.format != AV_PIX_FMT_YUVJ420P);
}

void CPictureFilter::Close()
{
  avfilter_graph_free(&m_graph);
  m_in = nullptr;
  m_out = nullptr;
}

bool CPictureFilter::Open(const AVFrame& picture)
{
  Close();
  m_width = picture.width;
  m_height = picture.height;
  m_format = picture.format;
  m_graph = avfilter_graph_alloc();
  AVBufferSrcParameters* parameters{av_buffersrc_parameters_alloc()};
  AVFilterInOut* outputs{avfilter_inout_alloc()};
  AVFilterInOut* inputs{avfilter_inout_alloc()};
  bool ok{false};
  if (m_graph && parameters && outputs && inputs)
  {
    m_graph->nb_threads = 1;
    parameters->format = picture.format;
    parameters->width = picture.width;
    parameters->height = picture.height;
    parameters->time_base = CLOCK;
    parameters->color_space = picture.colorspace;
    parameters->color_range = picture.color_range;
    m_in = avfilter_graph_alloc_filter(m_graph, avfilter_get_by_name("buffer"), "in");
    m_out = avfilter_graph_alloc_filter(m_graph, avfilter_get_by_name("buffersink"), "out");
    outputs->name = av_strdup("in");
    outputs->filter_ctx = m_in;
    inputs->name = av_strdup("out");
    inputs->filter_ctx = m_out;
    // each field a picture, of those that are fields: the others go through it as they are
    ok = m_in && m_out && av_buffersrc_parameters_set(m_in, parameters) >= 0 &&
         avfilter_init_str(m_in, nullptr) >= 0 && avfilter_init_str(m_out, nullptr) >= 0 &&
         avfilter_graph_parse_ptr(m_graph,
                                  "format=yuv420p|yuvj420p,"
                                  "bwdif=mode=send_field:parity=auto:deint=interlaced",
                                  &inputs, &outputs, nullptr) >= 0 &&
         avfilter_graph_config(m_graph, nullptr) >= 0;
  }
  avfilter_inout_free(&inputs);
  avfilter_inout_free(&outputs);
  av_free(parameters);
  CLog::Log(ok ? LOGINFO : LOGERROR, "CDiscPipWindow: the pictures ({}x{}, {}{}) {}", m_width,
            m_height, av_get_pix_fmt_name(static_cast<AVPixelFormat>(m_format)),
            picture.flags & AV_FRAME_FLAG_INTERLACED ? ", interlaced" : "",
            ok ? "are made whole, a picture of each field"
               : "cannot be made whole: those that need it are left out");
  m_failed = !ok;
  if (!ok)
    Close();
  return ok;
}

bool CPictureFilter::Give(AVFrame* picture)
{
  if (!picture)
    return m_graph && av_buffersrc_add_frame(m_in, nullptr) >= 0;
  const bool same{picture->width == m_width && picture->height == m_height &&
                  picture->format == m_format};
  if (same ? m_failed || (!m_graph && !Open(*picture)) : !Open(*picture))
    return false;
  return av_buffersrc_add_frame(m_in, picture) >= 0;
}

bool CPictureFilter::Take(AVFrame& picture)
{
  if (!m_graph || av_buffersink_get_frame(m_out, &picture) < 0)
    return false;
  const AVRational base{av_buffersink_get_time_base(m_out)};
  picture.pts = av_rescale_q(picture.pts, base, CLOCK);
  picture.duration = av_rescale_q(picture.duration, base, CLOCK);
  return true;
}

// ---------------------------------------------------------------------------------- CDiscPipWindow

CDiscPipWindow::CDiscPipWindow(CDVDClock& clock, CDVDOverlayContainer& overlays)
  : CThread("DiscPip"),
    m_clock(clock),
    m_overlays(overlays),
    m_picture(av_frame_alloc()),
    m_whole(av_frame_alloc())
{
  m_cope.Begin();
}

CDiscPipWindow::~CDiscPipWindow()
{
  m_bStop = true;
  m_wake.Set();
  StopThread(true);
  m_overlays.ClearPip();
  CLog::Log(LOGINFO, "CDiscPipWindow: ended, {} pictures shown and {} too late for the film",
            m_shown, m_late);
}

void CDiscPipWindow::Restart()
{
  m_packets.clear();
  m_bytes = 0;
  m_lastShown = -1.0;
  m_cope.Begin();
  ++m_flushes;
}

void CDiscPipWindow::Choose(const State& state)
{
  bool other;
  {
    std::unique_lock lock(m_section);
    other = state.choice.video != m_state.choice.video;
    m_state = state;
    if (other)
      Restart();
  }
  if (other)
    m_overlays.ClearPip();
  m_wake.Set();
}

void CDiscPipWindow::Add(Packet packet, int filmWidth, int filmHeight)
{
  {
    std::unique_lock lock(m_section);
    if (m_bytes > MOST_BYTES)
    {
      Restart();
      CLog::Log(LOGWARNING, "CDiscPipWindow: it does not keep up, what it was given is left out");
    }
    m_filmWidth = filmWidth;
    m_filmHeight = filmHeight;
    m_bytes += static_cast<size_t>(std::max(packet.data->iSize, 0));
    m_packets.push_back(std::move(packet));
  }
  if (!IsRunning() && !m_bStop)
    Create();
  m_wake.Set();
}

void CDiscPipWindow::Flush()
{
  {
    std::unique_lock lock(m_section);
    Restart();
  }
  m_overlays.ClearPip();
  m_wake.Set();
}

void CDiscPipWindow::Hold(double now)
{
  {
    std::unique_lock lock(m_section);
    Restart();
  }
  m_overlays.HoldPip(now);
  m_wake.Set();
}

bool CDiscPipWindow::SetSpeed(Speed speed)
{
  if (m_speed.exchange(speed) == speed)
    return false;
  Flush();
  return true;
}

CCope::Verdict CDiscPipWindow::Look(const CCope::Film& film)
{
  std::unique_lock lock(m_section);
  // (in fast forward pictures are left out, of the film and of the window)
  if (m_speed != Speed::NORMAL)
    return CCope::Verdict::COPES;
  return m_cope.Look(Now(), film);
}

bool CDiscPipWindow::Shown() const
{
  std::unique_lock lock(m_section);
  return m_lastShown >= 0.0 && m_clock.GetClock() < m_lastShown + 0.5 * DVD_TIME_BASE;
}

bool CDiscPipWindow::Open(const std::shared_ptr<const CDVDStreamInfo>& hints)
{
  if (m_hints == hints)
    return m_decoder != nullptr;
  if (m_decoder && m_hints->codec == hints->codec && m_hints->extradata == hints->extradata)
  {
    m_hints = hints;
    return true;
  }
  // another one follows: what the one before still holds is shown first
  DecodePacket(nullptr);
  m_hints = hints;
  m_decoder = OpenDecoder(*hints);
  m_wantKey = true;
  CLog::Log(m_decoder ? LOGINFO : LOGERROR, "CDiscPipWindow: its video ({}): {}",
            avcodec_get_name(hints->codec), m_decoder ? "decoded apart" : "no decoder");
  return m_decoder != nullptr;
}

void CDiscPipWindow::Process()
{
  // what it does is never as urgent as the film
  SetPriority(ThreadPriority::BELOW_NORMAL);
  double lastPts{DVD_NOPTS_VALUE};
  bool drained{true};

  while (!m_bStop)
  {
    Packet packet;
    {
      std::unique_lock lock(m_section);
      if (const unsigned int flushes{m_flushes}; flushes != m_flushesSeen)
      {
        m_flushesSeen = flushes;
        m_wantKey = true;
        m_inTime = false;
        drained = true;
        lastPts = DVD_NOPTS_VALUE;
        m_part.reset();
        m_filter.Close();
        if (m_decoder)
          avcodec_flush_buffers(m_decoder.get());
      }
      if (!m_packets.empty())
      {
        packet = std::move(m_packets.front());
        m_packets.pop_front();
        m_bytes -= static_cast<size_t>(std::max(packet.data->iSize, 0));
      }
    }

    if (!packet.data)
    {
      // the last pictures, which wait for something to follow them
      if (!drained && lastPts != DVD_NOPTS_VALUE && m_clock.GetClock() > lastPts - LAST_LEAD)
      {
        DecodeTail(lastPts);
        DecodePacket(nullptr);
        drained = true;
        continue;
      }
      m_wake.Wait(drained ? 1000ms : 20ms);
      continue;
    }

    if (m_speed == Speed::NONE || packet.data->iSize <= 0)
      continue;
    if (packet.part &&
        (!m_part || std::abs(m_part->from - packet.part->from) > DVD_MSEC_TO_TIME(1)))
    {
      // each part begins with a key picture. What the one before still holds is of that one
      if (m_part)
        DecodePacket(nullptr);
      m_part = packet.part;
    }
    if (!Open(packet.hints))
      continue;
    if (const double pts{packet.data->pts}; pts != DVD_NOPTS_VALUE)
      lastPts = lastPts == DVD_NOPTS_VALUE ? pts : std::max(lastPts, pts);
    drained = false;
    m_shift = packet.titleShift;
    m_last.assign(packet.data->pData, packet.data->pData + packet.data->iSize);
    m_lastTime = packet.data->pts;
    m_pid = packet.pid;
    DecodePacket(&packet);
  }
}

void CDiscPipWindow::DecodeTail(double lastPts)
{
  std::shared_ptr<const CTail> tail;
  {
    std::unique_lock lock(m_section);
    tail = m_state.tail;
  }
  if (!tail || !m_hints || !m_decoder)
    return;
  CTail::Picture before;
  const std::vector<CTail::Picture> pictures{
      tail->After(static_cast<uint16_t>(m_pid), m_last, before)};
  // the times of the stream, 33 bits of 1/90000 s, to those of the player: by the last packet that
  // came, whose times are known in both
  if (pictures.empty() || !before.pts || m_lastTime == DVD_NOPTS_VALUE)
    return;
  const auto time{[&](const std::optional<int64_t>& stream) -> double
                  {
                    if (!stream)
                      return DVD_NOPTS_VALUE;
                    int64_t since{(*stream - *before.pts) & 0x1FFFFFFFF};
                    if (since > 0xFFFFFFFF)
                      since -= 0x200000000;
                    return m_lastTime + static_cast<double>(since) * DVD_TIME_BASE / 90000.0;
                  }};
  for (const CTail::Picture& picture : pictures)
  {
    DemuxPacket* data{CDVDDemuxUtils::AllocateDemuxPacket(static_cast<int>(picture.data.size()))};
    if (!data)
      return;
    std::memcpy(data->pData, picture.data.data(), picture.data.size());
    data->iSize = static_cast<int>(picture.data.size());
    data->pts = time(picture.pts);
    data->dts = time(picture.dts);
    Packet packet;
    packet.data.reset(data, FreePacket());
    DecodePacket(&packet);
  }
  CLog::Log(LOGDEBUG, "CDiscPipWindow: its last {} pictures, after {:.3f} s, from the disc",
            pictures.size(), lastPts / DVD_TIME_BASE);
}

void CDiscPipWindow::DecodePacket(const Packet* packet)
{
  if (!m_decoder)
    return;
  Decode(*m_decoder, packet ? packet->data.get() : nullptr);
  // (what the demuxer says of a stream that begins later than the film is not its rate: 90000/1)
  if (const AVRational rate{m_decoder->framerate}; rate.num > 0 && rate.den > 0)
  {
    if (const double fps{av_q2d(rate)}; fps > 5.0 && fps < 125.0)
      m_pictureTime = DVD_TIME_BASE / fps;
  }

  while (!m_bStop && avcodec_receive_frame(m_decoder.get(), m_picture.get()) >= 0)
  {
    // from the first picture that needs none before it
    if (m_wantKey && !(m_picture->flags & AV_FRAME_FLAG_KEY))
      continue;
    m_wantKey = false;
    if (m_picture->best_effort_timestamp == AV_NOPTS_VALUE)
      continue;
    m_picture->pts = m_picture->best_effort_timestamp;
    m_picture->duration = std::llround(m_pictureTime * (1.0 + m_picture->repeat_pict / 2.0));
    Take(*m_picture);
  }
  if (packet)
    return;
  // there are no more: neither in the filter
  if (m_filter.Give(nullptr))
  {
    while (!m_bStop && m_filter.Take(*m_whole))
      Show(*m_whole);
  }
  m_filter.Close();
  avcodec_flush_buffers(m_decoder.get());
  m_wantKey = true;
}

void CDiscPipWindow::Take(AVFrame& picture)
{
  if (!m_filter.Active() && !CPictureFilter::Wanted(picture))
  {
    Show(picture);
    return;
  }
  if (!m_filter.Give(&picture))
    return;
  while (!m_bStop && m_filter.Take(*m_whole))
    Show(*m_whole);
}

bool CDiscPipWindow::WaitUntilDue(double pts)
{
  while (!m_bStop && m_flushesSeen == m_flushes)
  {
    const double early{pts - m_clock.GetClock() - LEAD};
    if (early <= 0.0)
      return true;
    m_wake.Wait(std::chrono::milliseconds(
        std::clamp(static_cast<int>(early / DVD_MSEC_TO_TIME(1)), 1, 40)));
  }
  return false;
}

void CDiscPipWindow::Show(const AVFrame& picture)
{
  const double pts{static_cast<double>(picture.pts)};
  const double time{picture.duration > 0 ? static_cast<double>(picture.duration) : m_pictureTime};
  // (those before its part are there for others that need them, and so are those after it)
  if (m_part && (pts + time / 2 < m_part->from || pts + time / 2 >= m_part->to))
    return;
  if (!WaitUntilDue(pts))
    return;
  const bool late{pts + time < m_clock.GetClock()};

  auto shown{std::shared_ptr<AVFrame>(late ? nullptr : av_frame_clone(&picture), FreeFrame())};
  auto overlay{std::make_shared<CDVDOverlayPip>(shown)};
  overlay->iPTSStartTime = pts;
  overlay->iPTSStopTime = pts + time;

  std::unique_lock lock(m_section);
  // (a flush since: it is of what was left)
  if (m_flushesSeen != m_flushes || m_bStop || !m_state.playlist)
    return;
  // the place it has at the middle of the picture, as the film takes its overlays
  const std::optional<At> at{AtTime(*m_state.playlist, ToPlaylistTime(pts + m_shift + time / 2))};
  const Block* block{at ? BlockOf(*m_state.playlist, at->item, m_state.choice.video) : nullptr};
  std::optional<uint32_t> ownTime;
  if (m_part && m_part->clipShift)
    ownTime = static_cast<uint32_t>(ToPlaylistTime(pts + *m_part->clipShift + time / 2));
  const Place* place{block ? PlaceOf(*block, at->time, ownTime) : nullptr};
  // (the whole screen needs no place)
  constexpr Place NONE;
  if (!place && at && m_state.choice.size == 0xF)
    place = &NONE;
  if (!place || (m_speed == Speed::FORWARD && !(block && block->inTrickPlay)))
    return;
  m_cope.Picture(Now(), late);
  if (!shown)
  {
    // (those before the first one in time are of before it was turned on)
    m_late += m_inTime ? 1 : 0;
    return;
  }
  m_inTime = true;
  const std::optional<Rect> window{Window(*place, m_state.choice.size, picture.width,
                                          picture.height, m_filmWidth, m_filmHeight)};
  if (!window)
    return;
  overlay->x = window->x;
  overlay->y = window->y;
  overlay->width = window->width;
  overlay->height = window->height;
  overlay->lumaKey = block ? block->lumaKey : std::nullopt;
  m_overlays.AddPip(overlay);
  m_lastShown = pts;
  ++m_shown;
}
