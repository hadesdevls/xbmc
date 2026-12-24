/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HdrPicture.h"

#include "ServiceBroker.h"
#include "filesystem/File.h"
#include "guilib/FFmpegImage.h"
#include "settings/DisplaySettings.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/Resolution.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/mem.h>
}

namespace KODI::PICTURES::HDRPICTURE
{
namespace
{
constexpr const char* STILL_PREFIX = "special://temp/hades-hdr-picture-";
constexpr size_t PROBE_BYTES = 2 * 1024 * 1024;
constexpr size_t SEEN_LIMIT = 4096;

std::mutex g_lock;
std::map<std::string, HDRSTILL::Signal> g_seen;
int g_next = 0;

std::string MimeOf(const std::string& path)
{
  const std::string ext = StringUtils::ToLower(URIUtils::GetExtension(path));
  if (ext == ".avif")
    return "image/avif";
  if (ext == ".heic" || ext == ".heif")
    return "image/heic";
  return "";
}

struct Memory
{
  const uint8_t* data;
  size_t size;
  size_t pos;
};

int ReadMemory(void* opaque, uint8_t* buf, int size)
{
  auto* m = static_cast<Memory*>(opaque);
  const size_t n = std::min(static_cast<size_t>(size), m->size - m->pos);
  if (n == 0)
    return AVERROR_EOF;
  std::memcpy(buf, m->data + m->pos, n);
  m->pos += n;
  return static_cast<int>(n);
}

int64_t SeekMemory(void* opaque, int64_t offset, int whence)
{
  auto* m = static_cast<Memory*>(opaque);
  if (whence == AVSEEK_SIZE)
    return static_cast<int64_t>(m->size);
  int64_t to = offset;
  if ((whence & ~AVSEEK_FORCE) == SEEK_CUR)
    to += static_cast<int64_t>(m->pos);
  else if ((whence & ~AVSEEK_FORCE) == SEEK_END)
    to += static_cast<int64_t>(m->size);
  if (to < 0 || to > static_cast<int64_t>(m->size))
    return -1;
  m->pos = static_cast<size_t>(to);
  return to;
}

HDRSTILL::Signal FirstTileSignal(AVFormatContext* fc)
{
  AVPacket* pkt = av_packet_alloc();
  AVFrame* frame = av_frame_alloc();
  HDRSTILL::Signal signal = HDRSTILL::Signal::NONE;
  bool done = !pkt || !frame;
  while (!done && av_read_frame(fc, pkt) >= 0)
  {
    const AVCodecParameters* par = fc->streams[pkt->stream_index]->codecpar;
    if (par->codec_type == AVMEDIA_TYPE_VIDEO)
    {
      const AVCodec* codec = avcodec_find_decoder(par->codec_id);
      AVCodecContext* ctx = codec ? avcodec_alloc_context3(codec) : nullptr;
      if (ctx && avcodec_parameters_to_context(ctx, par) >= 0 &&
          avcodec_open2(ctx, codec, nullptr) >= 0 && avcodec_send_packet(ctx, pkt) >= 0 &&
          avcodec_send_packet(ctx, nullptr) >= 0 && avcodec_receive_frame(ctx, frame) >= 0)
        signal = HDRSTILL::SignalOf(frame);
      avcodec_free_context(&ctx);
      done = true;
    }
    av_packet_unref(pkt);
  }
  av_frame_free(&frame);
  av_packet_free(&pkt);
  return signal;
}

// the transfer of the picture as the file's header says it (its streams: the item, or the tiles of its grid)
HDRSTILL::Signal Probe(const std::vector<uint8_t>& head, const std::string& mime)
{
  Memory m{head.data(), head.size(), 0};
  constexpr int BUFFER = 64 * 1024;
  auto* buffer = static_cast<unsigned char*>(av_malloc(BUFFER));
  AVIOContext* io =
      buffer ? avio_alloc_context(buffer, BUFFER, 0, &m, ReadMemory, nullptr, SeekMemory) : nullptr;
  if (!io)
  {
    av_free(buffer);
    return HDRSTILL::Signal::NONE;
  }
  AVFormatContext* fc = avformat_alloc_context();
  HDRSTILL::Signal signal = HDRSTILL::Signal::NONE;
  if (fc)
  {
    fc->pb = io;
    const AVInputFormat* format = av_find_input_format(mime == "image/avif" ? "avif" : "heic");
    if (avformat_open_input(&fc, nullptr, format, nullptr) == 0)
    {
      for (unsigned int i = 0; i < fc->nb_streams && signal == HDRSTILL::Signal::NONE; ++i)
      {
        const AVCodecParameters* par = fc->streams[i]->codecpar;
        if (par->codec_type != AVMEDIA_TYPE_VIDEO)
          continue;
        if (par->color_trc == AVCOL_TRC_SMPTE2084)
          signal = HDRSTILL::Signal::PQ;
        else if (par->color_trc == AVCOL_TRC_ARIB_STD_B67)
          signal = HDRSTILL::Signal::HLG;
      }
      // the tiles of a grid (HEIF, AVIF) carry no colour of their own in the header (the grid item has it):
      // the first tile decoded says it, as the slideshow's canvas takes it (CFFmpegImage)
      if (signal == HDRSTILL::Signal::NONE && fc->nb_stream_groups > 0 &&
          fc->stream_groups[0]->type == AV_STREAM_GROUP_PARAMS_TILE_GRID)
        signal = FirstTileSignal(fc);
      avformat_close_input(&fc);
    }
    else
      fc = nullptr; // (freed by avformat_open_input on failure)
  }
  av_freep(&io->buffer);
  avio_context_free(&io);
  return signal;
}
} // unnamed namespace

HDRSTILL::Signal SignalOfFile(const std::string& path)
{
  const std::string mime = MimeOf(path);
  if (mime.empty())
    return HDRSTILL::Signal::NONE;
  {
    std::unique_lock lock(g_lock);
    if (const auto it = g_seen.find(path); it != g_seen.end())
      return it->second;
  }
  std::vector<uint8_t> head(PROBE_BYTES);
  XFILE::CFile file;
  ssize_t got = 0;
  if (file.Open(path))
  {
    while (got < static_cast<ssize_t>(head.size()))
    {
      const ssize_t n = file.Read(head.data() + got, head.size() - got);
      if (n <= 0)
        break;
      got += n;
    }
    file.Close();
  }
  head.resize(std::max<ssize_t>(got, 0));
  const HDRSTILL::Signal signal = head.empty() ? HDRSTILL::Signal::NONE : Probe(head, mime);
  if (signal != HDRSTILL::Signal::NONE)
    CLog::Log(LOGINFO, "HDR picture: {} is a picture of {}: shown by the video player",
              CURL::GetRedacted(path), HDRSTILL::SignalName(signal));
  std::unique_lock lock(g_lock);
  if (g_seen.size() >= SEEN_LIMIT)
    g_seen.clear();
  g_seen[path] = signal;
  return signal;
}

void MarkFailed(const std::string& path)
{
  std::unique_lock lock(g_lock);
  g_seen[path] = HDRSTILL::Signal::NONE;
}

bool IsStill(const std::string& path)
{
  return StringUtils::StartsWith(path, STILL_PREFIX);
}

std::string MakeStillFile(const std::string& path, int64_t holdMs)
{
  const auto start = std::chrono::steady_clock::now();
  std::vector<uint8_t> data;
  XFILE::CFile file;
  if (file.LoadFile(path, data) <= 0)
  {
    CLog::Log(LOGERROR, "HDR picture: {} could not be read", CURL::GetRedacted(path));
    return "";
  }
  CFFmpegImage image(MimeOf(path));
  if (!image.LoadImageFromMemory(data.data(), static_cast<unsigned int>(data.size()), 0, 0) ||
      !image.GetDecodedFrame())
  {
    CLog::Log(LOGERROR, "HDR picture: {} could not be decoded", CURL::GetRedacted(path));
    return "";
  }
  const AVFrame* frame = image.GetDecodedFrame();
  HDRSTILL::Options options;
  const RESOLUTION_INFO desktop = CDisplaySettings::GetInstance().GetResolutionInfo(RES_DESKTOP);
  if (desktop.iWidth > 0 && desktop.iHeight > 0)
  {
    options.maxWidth = desktop.iWidth;
    options.maxHeight = desktop.iHeight;
  }
  // the display's own rate, so that no mode is changed for a photo
  const float fps = CServiceBroker::GetWinSystem()
                        ? CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS()
                        : 60.0f;
  options.fpsNum = std::max(1, static_cast<int>(std::lround((fps > 1.0f ? fps : 60.0f) * 1000.0f)));
  options.fpsDen = 1000;
  options.holdMs = holdMs;
  options.orientation =
      image.Orientation() >= 1 && image.Orientation() <= 8 ? image.Orientation() : 1;
  std::vector<uint8_t> still;
  std::string why;
  int width = 0, height = 0;
  if (!HDRSTILL::Make(frame, options, still, why, &width, &height))
  {
    CLog::Log(LOGERROR, "HDR picture: {}: no still: {}", CURL::GetRedacted(path), why);
    return "";
  }
  std::string out;
  {
    std::unique_lock lock(g_lock);
    out = StringUtils::Format("{}{}.mkv", STILL_PREFIX, g_next);
    g_next = 1 - g_next;
  }
  XFILE::CFile writer;
  if (!writer.OpenForWrite(out, true) ||
      writer.Write(still.data(), still.size()) != static_cast<ssize_t>(still.size()))
  {
    CLog::Log(LOGERROR, "HDR picture: {} could not be written", out);
    writer.Close();
    return "";
  }
  writer.Close();
  CLog::Log(LOGINFO,
            "HDR picture: {}: {} {}x{} (orientation {}) made {}x{} at {}/{} frames a second, shown "
            "{} ms, in {} ms",
            CURL::GetRedacted(path), HDRSTILL::SignalName(HDRSTILL::SignalOf(frame)), frame->width,
            frame->height, options.orientation, width, height, options.fpsNum, options.fpsDen,
            holdMs,
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                  start)
                .count());
  return out;
}
} // namespace KODI::PICTURES::HDRPICTURE
