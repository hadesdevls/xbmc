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
#include "pictures/HdrGainMap.h"
#include "pictures/HdrGainMapHeif.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/Resolution.h"
#include "windowing/WinSystem.h"
#ifdef HAVE_DVBRIDGE
#include "utils/DisplayInfo.h"
#include "windowing/gbm/WinSystemGbm.h"
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/frame.h>
#include <libavutil/mem.h>
}

namespace KODI::PICTURES::HDRPICTURE
{
namespace
{
constexpr const char* STILL_PREFIX = "special://temp/hades-hdr-picture-";
constexpr size_t PROBE_BYTES = 2 * 1024 * 1024;
// a JPEG's segments before its first scan (where its gain map is said) are read in steps, at most this much of it
constexpr size_t JPEG_STEP_BYTES = 64 * 1024;
constexpr size_t JPEG_PROBE_BYTES = 512 * 1024;
constexpr size_t SEEN_LIMIT = 4096;

std::mutex g_lock;
// what the file itself says
struct Seen
{
  // a JPEG's answer (whether it has a gain map, whatever the display); an AVIF's or a HEIF's base's
  HDRSTILL::Signal signal{HDRSTILL::Signal::NONE};
  // an AVIF's or a HEIF's gain map of ISO 21496-1
  HDRGAINMAPHEIF::Facts gainMap;
};
std::map<std::string, Seen> g_seen;
int g_next = 0;

constexpr const char* MIME_JPEG = "image/jpeg";

// what FFmpeg is told the file is (it finds the format of both itself)
const char* FormatOf(const std::string& mime)
{
  return mime == "image/avif" ? "avif" : "heic";
}

std::string MimeOf(const std::string& path)
{
  const std::string ext = StringUtils::ToLower(URIUtils::GetExtension(path));
  if (ext == ".avif")
    return "image/avif";
  if (ext == ".heic" || ext == ".heif")
    return "image/heic";
  if (ext == ".jpg" || ext == ".jpeg")
    return MIME_JPEG;
  return "";
}

// a gain map is shown in HDR where HDR10 goes out (the display takes it and HDR is on in the settings) and this Kodi
// has libultrahdr; elsewhere the JPEG is its SDR picture, drawn by the slideshow, and its file is not read for this
bool GainMapShown()
{
  CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
  return HDRGAINMAP::HasDecoder() && winSystem && winSystem->IsHDRDisplaySettingEnabled() &&
         winSystem->GetDisplayHDRCapabilities().SupportsHDR10();
}

// HDR10 goes out: the display takes it and HDR is on in the settings (an AVIF or a HEIF with a gain map is then shown
// in HDR, its rendition made by Hades)
bool Hdr10Out()
{
  CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
  return winSystem && winSystem->IsHDRDisplaySettingEnabled() &&
         winSystem->GetDisplayHDRCapabilities().SupportsHDR10();
}

// the headroom of the display for a gain map (log2 of its peak over the SDR white of 203 cd/m2): of the peak set for
// the mapping of HDR10 to the display where that is on, else of the one its EDID gives; INFINITY where none is known
// (a base of SDR then takes the whole of its map, as a JPEG does; a base of HDR is shown as it is)
double DisplayHeadroom()
{
  double peak = 0.0;
#ifdef HAVE_DVBRIDGE
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (settings && settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10MAP) &&
      settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10MAP) != 0 &&
      settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10PEAK))
    peak = settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10PEAK);
  else if (const auto* gbm =
               dynamic_cast<const KODI::WINDOWING::GBM::CWinSystemGbm*>(CServiceBroker::GetWinSystem()))
    if (const auto info = gbm->DeclaredDisplay())
      peak = static_cast<double>(info->DesiredContentMaxLuminance());
#endif
  return GAINMAPMATH::Headroom(peak);
}

// the segments of a JPEG's head, read in steps until they are all read (or JPEG_PROBE_BYTES)
HDRGAINMAP::JpegFacts ReadJpegFacts(XFILE::CFile& file)
{
  std::vector<uint8_t> head;
  HDRGAINMAP::JpegFacts facts;
  while (head.size() < JPEG_PROBE_BYTES)
  {
    const size_t at = head.size();
    head.resize(at + JPEG_STEP_BYTES);
    size_t got = 0;
    while (got < JPEG_STEP_BYTES)
    {
      const ssize_t n = file.Read(head.data() + at + got, JPEG_STEP_BYTES - got);
      if (n <= 0)
        break;
      got += static_cast<size_t>(n);
    }
    head.resize(at + got);
    facts = HDRGAINMAP::ScanJpeg(head.data(), head.size());
    if (!facts.jpeg || facts.complete || got < JPEG_STEP_BYTES)
      break;
  }
  return facts;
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
  const bool jpeg = mime == MIME_JPEG;
  if (jpeg && !GainMapShown())
    return HDRSTILL::Signal::NONE;
  // (an AVIF or a HEIF with a gain map: shown as HDR10 goes out now, whatever it did when the file was read)
  const bool hdr10 = !jpeg && Hdr10Out();
  {
    std::unique_lock lock(g_lock);
    if (const auto it = g_seen.find(path); it != g_seen.end())
      return jpeg ? it->second.signal
                  : HDRGAINMAPHEIF::SignalFor(it->second.gainMap, hdr10, it->second.signal);
  }
  HDRSTILL::Signal signal = HDRSTILL::Signal::NONE;
  HDRGAINMAPHEIF::Facts gainMap;
  XFILE::CFile file;
  if (jpeg)
  {
    if (file.Open(path))
    {
      const HDRGAINMAP::JpegFacts facts = ReadJpegFacts(file);
      file.Close();
      signal = HDRGAINMAP::SignalOf(StringUtils::ToLower(URIUtils::GetExtension(path)), facts, true,
                                    HDRGAINMAP::HasDecoder());
    }
  }
  else
  {
    std::vector<uint8_t> head(PROBE_BYTES);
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
    signal = head.empty() ? HDRSTILL::Signal::NONE : Probe(head, mime);
    // its gain map, as its head says it; where the head names a 'tmap' item but does not hold its parameters (they
    // come later in a file larger than the head), as the whole file says it
    gainMap = HDRGAINMAPHEIF::Inspect(head.data(), head.size(), FormatOf(mime));
    if (gainMap.tmapItem && !gainMap.gainMap && head.size() == PROBE_BYTES)
    {
      std::vector<uint8_t> whole;
      if (file.LoadFile(path, whole) > 0)
        gainMap = HDRGAINMAPHEIF::Inspect(whole.data(), whole.size(), FormatOf(mime));
    }
  }
  const HDRSTILL::Signal shown = jpeg ? signal : HDRGAINMAPHEIF::SignalFor(gainMap, hdr10, signal);
  if (shown != HDRSTILL::Signal::NONE)
    CLog::Log(LOGINFO, "HDR picture: {} is a picture of {}{}: shown by the video player",
              CURL::GetRedacted(path),
              !jpeg && !gainMap.gainMap ? ""
              : gainMap.BaseHdr()       ? "HDR with a gain map, in "
                                        : "SDR with a gain map, in ",
              HDRSTILL::SignalName(shown));
  else if (gainMap.BaseHdr())
    CLog::Log(LOGINFO,
              "HDR picture: {} is a picture of HDR with a gain map: drawn by the slideshow from its SDR "
              "rendition (HDR10 does not go out)",
              CURL::GetRedacted(path));
  std::unique_lock lock(g_lock);
  if (g_seen.size() >= SEEN_LIMIT)
    g_seen.clear();
  g_seen[path] = Seen{signal, gainMap};
  return shown;
}

void MarkFailed(const std::string& path)
{
  std::unique_lock lock(g_lock);
  g_seen[path] = Seen{};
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
  const std::string mime = MimeOf(path);
  const bool jpeg = mime == MIME_JPEG;
  // a JPEG with a gain map: its HDR rendition (HdrGainMap.h); an AVIF or a HEIF with a gain map of ISO 21496-1: its
  // rendition for the display's headroom (HdrGainMapHeif.h); any other AVIF or HEIF, and one of a base of HDR that
  // the display takes as it is: decoded as the slideshow does
  std::unique_ptr<AVFrame, void (*)(AVFrame*)> rendition(nullptr,
                                                         [](AVFrame* f) { av_frame_free(&f); });
  std::optional<CFFmpegImage> image;
  int orientation = 1;
  const AVFrame* frame = nullptr;
  std::string what;
  if (!jpeg)
  {
    const HDRGAINMAPHEIF::Facts gainMap = HDRGAINMAPHEIF::Inspect(data.data(), data.size(), FormatOf(mime));
    const double headroom = DisplayHeadroom();
    const double weight = gainMap.gainMap ? GAINMAPMATH::Weight(gainMap.params, headroom) : 0.0;
    if (gainMap.gainMap && !(gainMap.BaseHdr() && weight == 0.0))
    {
      std::string why;
      HDRGAINMAPHEIF::Made made;
      rendition.reset(HDRGAINMAPHEIF::Render(data.data(), data.size(), FormatOf(mime), headroom,
                                             HDRGAINMAPHEIF::Target::PQ, why, &made));
      if (rendition)
      {
        frame = rendition.get();
        orientation = made.orientation;
        what = StringUtils::Format("the gain map's rendition (weight {:.3f}, for a headroom of {:.2f}; its base {}, "
                                   "applied in {}) in ",
                                   made.weight, headroom, made.base, made.primaries);
      }
      else if (!gainMap.BaseHdr())
      {
        CLog::Log(LOGERROR, "HDR picture: {}: no HDR from its gain map: {}", CURL::GetRedacted(path), why);
        return "";
      }
      else
        CLog::Log(LOGWARNING, "HDR picture: {}: its base of HDR shown, not its gain map's rendition: {}",
                  CURL::GetRedacted(path), why);
    }
  }
  if (jpeg)
  {
    std::string why;
    const double headroom = DisplayHeadroom();
    double weight = 1.0;
    rendition.reset(HDRGAINMAP::DecodeToPq(data.data(), data.size(), headroom, why, &weight));
    if (!rendition)
    {
      CLog::Log(LOGERROR, "HDR picture: {}: no HDR from its gain map: {}", CURL::GetRedacted(path),
                why);
      return "";
    }
    frame = rendition.get();
    orientation = HDRGAINMAP::ScanJpeg(data.data(), data.size()).orientation;
    what = StringUtils::Format("the gain map's rendition (weight {:.3f}, for a headroom of {:.2f}) in ", weight,
                               headroom);
  }
  else if (!frame)
  {
    image.emplace(mime);
    // (its base as it is: of HDR here)
    image->SetSdrRendition(false);
    if (!image->LoadImageFromMemory(data.data(), static_cast<unsigned int>(data.size()), 0, 0) ||
        !image->GetDecodedFrame())
    {
      CLog::Log(LOGERROR, "HDR picture: {} could not be decoded", CURL::GetRedacted(path));
      return "";
    }
    frame = image->GetDecodedFrame();
    orientation = image->Orientation();
  }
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
  options.orientation = orientation >= 1 && orientation <= 8 ? orientation : 1;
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
            "HDR picture: {}: {}{} {}x{} (orientation {}) made {}x{} at {}/{} frames a second, "
            "shown {} ms, in {} ms",
            CURL::GetRedacted(path), what, HDRSTILL::SignalName(HDRSTILL::SignalOf(frame)), frame->width, frame->height,
            options.orientation, width, height, options.fpsNum, options.fpsDen, holdMs,
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                  start)
                .count());
  return out;
}
} // namespace KODI::PICTURES::HDRPICTURE
