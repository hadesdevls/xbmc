/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDDemuxFFmpeg.h"

#include "BlurayAnalysis.h"
#include "BlurayVc1Rate.h"
#include "DVDDemuxUtils.h"
#include "DVDInputStreams/DVDInputStream.h"
#include "DVDInputStreams/DVDInputStreamNavigator.h"
#include "FieldCadenceProbe.h"
#include "Mpeg2SoftTelecine.h"
#ifdef HAVE_LIBBLURAY
#include "DVDInputStreams/BluraySecondaryStreams.h"
#include "DVDInputStreams/DVDInputStreamBluray.h"
#endif
#include "DVDInputStreams/DVDInputStreamFFmpeg.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "commons/Exception.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "cores/FFmpeg.h"
#include "cores/MenuType.h"
#include "cores/VideoPlayer/DVDCodecs/Video/MultiviewPacker.h"
#include "cores/VideoPlayer/MultiviewChoice.h"
#ifdef HAVE_LIBBLURAY
#include "DVDInputStreams/DVDInputStreamBlurayFile.h"
#endif
#include "filesystem/CurlFile.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/HttpSourceMemory.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/SystemClock.h"
#include "utils/Av1Obu.h"
#include "utils/FontUtils.h"
#include "utils/HdrColour.h"
#include "utils/LanguageTag.h"
#include "utils/LogPrivacy.h"
#include "utils/ProgressiveVideo.h"
#include "utils/StreamUtils.h"
#include "utils/StringUtils.h"
#include "utils/SystemInfo.h"
#include "utils/URIUtils.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WholeMultiple.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <tuple>
#include <utility>
#include <vector>

#ifdef TARGET_POSIX
#include <stdint.h>
#endif

extern "C"
{
#include <libavutil/channel_layout.h>
#include <libavutil/dict.h>
#include <libavutil/display.h>
#include <libavutil/dovi_meta.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libavutil/stereo3d.h>
}

#ifdef HAVE_DVBRIDGE
#include "DVHdr10Plus.h"
#include "StreamGroupStreams.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "dvbridge_probe.h"
#endif

using namespace KODI::UTILS;
using namespace std::chrono_literals;

struct StereoModeConversionMap
{
  const char*          name;
  const char*          mode;
};

// we internally use the matroska string representation of stereoscopic modes.
// This struct is a conversion map to convert stereoscopic mode values
// from asf/wmv to the internally used matroska ones
static const struct StereoModeConversionMap WmvToInternalStereoModeMap[] =
{
  { "SideBySideRF",             "right_left" },
  { "SideBySideLF",             "left_right" },
  { "OverUnderRT",              "bottom_top" },
  { "OverUnderLT",              "top_bottom" },
  {}
};

namespace
{
const std::vector<std::string> font_mimetypes = {"application/x-truetype-font",
                                                 "application/vnd.ms-opentype",
                                                 "application/x-font-ttf",
                                                 "application/x-font", // probably incorrect
                                                 "application/font-sfnt",
                                                 "font/collection",
                                                 "font/otf",
                                                 "font/sfnt",
                                                 "font/ttf"};

bool AttachmentIsFont(const AVDictionaryEntry* dict)
{
  if (dict)
  {
    const std::string mimeType = dict->value;
    return std::find_if(font_mimetypes.begin(), font_mimetypes.end(),
                        [&mimeType](const std::string& str) { return str == mimeType; }) !=
           font_mimetypes.end();
  }
  return false;
}

// Hades: the codecs whose rate BlurayVc1Rate.h looks at
KODI::BLURAYVC1::Codec FieldRateCodecOf(AVCodecID codec)
{
  switch (codec)
  {
    case AV_CODEC_ID_VC1:
      return KODI::BLURAYVC1::Codec::VC1;
    case AV_CODEC_ID_H264:
      return KODI::BLURAYVC1::Codec::H264;
    case AV_CODEC_ID_MPEG2VIDEO:
      return KODI::BLURAYVC1::Codec::MPEG2;
    default:
      return KODI::BLURAYVC1::Codec::OTHER;
  }
}
} // namespace

std::string CDemuxStreamAudioFFmpeg::GetStreamName()
{
  if (!m_stream)
    return "";
  if (!m_description.empty())
    return m_description;
  else
    return CDemuxStream::GetStreamName();
}

std::string CDemuxStreamSubtitleFFmpeg::GetStreamName()
{
  if (!m_stream)
    return "";
  if (!m_description.empty())
    return m_description;
  else
    return CDemuxStream::GetStreamName();
}

std::string CDemuxStreamVideoFFmpeg::GetStreamName()
{
  if (!m_stream)
    return "";
  if (!m_description.empty())
    return m_description;
  else
    return CDemuxStream::GetStreamName();
}

CDemuxParserFFmpeg::~CDemuxParserFFmpeg()
{
  if (m_codecCtx)
    avcodec_free_context(&m_codecCtx);
  if (m_parserCtx)
  {
    av_parser_close(m_parserCtx);
    m_parserCtx = nullptr;
  }
}

static int interrupt_cb(void* ctx)
{
  CDVDDemuxFFmpeg* demuxer = static_cast<CDVDDemuxFFmpeg*>(ctx);
  if (demuxer && demuxer->Aborted())
    return 1;
  return 0;
}


////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////
/*
static int dvd_file_open(URLContext* h, const char* filename, int flags)
{
  return -1;
}
*/

static int dvd_file_read(void* h, uint8_t* buf, int size)
{
  if (interrupt_cb(h))
    return AVERROR_EXIT;

  CDVDDemuxFFmpeg* demuxer = static_cast<CDVDDemuxFFmpeg*>(h);
  std::shared_ptr<CDVDInputStream> pInputStream = demuxer->m_pInput;
  demuxer->InputReadBegins();
  int len = pInputStream->Read(buf, size);
  demuxer->InputReadEnded();
  if (len == 0)
    return AVERROR_EOF;
  else
    return len;
}
/*
static int dvd_file_write(URLContext* h, uint8_t* buf, int size)
{
  return -1;
}
*/
static int64_t dvd_file_seek(void* h, int64_t pos, int whence)
{
  if (interrupt_cb(h))
    return AVERROR_EXIT;

  std::shared_ptr<CDVDInputStream> pInputStream = static_cast<CDVDDemuxFFmpeg*>(h)->m_pInput;
  if (whence == AVSEEK_SIZE)
    return pInputStream->GetLength();
  else
    return pInputStream->Seek(pos, whence & ~AVSEEK_FORCE);
}

////////////////////////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////////////////////////

CDVDDemuxFFmpeg::CDVDDemuxFFmpeg() : CDVDDemux()
{
  m_pFormatContext = NULL;
  m_ioContext = NULL;
  m_currentPts = DVD_NOPTS_VALUE;
  m_bMatroska = false;
  m_bAVI = false;
  m_bSup = false;
  m_speed = DVD_PLAYSPEED_NORMAL;
  m_program = UINT_MAX;
  m_pkt.result = -1;
  memset(&m_pkt.pkt, 0, sizeof(AVPacket));
  m_streaminfo = true; /* set to true if we want to look for streams before playback */
  m_checkTransportStream = false;
  m_dtsAtDisplayTime = DVD_NOPTS_VALUE;
}

CDVDDemuxFFmpeg::~CDVDDemuxFFmpeg()
{
  StopTimelineScan(); // (Hades)
  Dispose();
  ff_flush_avutil_log_buffers();
}

bool CDVDDemuxFFmpeg::Aborted()
{
  if (m_abortRequested)
    return true;

  if (m_cancelCheck && m_cancelCheck())
    return true;

  if (m_timeout.IsTimePast())
    return true;

  return m_pInput && m_pInput->Aborted();
}

void CDVDDemuxFFmpeg::InputReadBegins()
{
  if (m_inputReadsWait)
    m_readStall.Begin(m_timeout);
}

void CDVDDemuxFFmpeg::InputReadEnded()
{
  if (!m_inputReadsWait)
    return;

  const std::chrono::milliseconds waited = m_readStall.End(m_timeout, m_abortRequested);
  if (waited <= std::chrono::milliseconds::zero())
    return;

  // a line a minute at most: a drive that answers slowly would write one for each read
  const auto now = std::chrono::steady_clock::now();
  if (m_readStallToldAt && now - *m_readStallToldAt < std::chrono::minutes(1))
  {
    ++m_readStallsUntold;
    return;
  }
  CLog::Log(LOGINFO,
            "CDVDDemuxFFmpeg: a read of {} waited {} ms for its {}; that wait does not count "
            "against the time the demuxer has for a packet, whose end would be taken for an abort "
            "and end the video ({} more such reads since the last line)",
            CURL::GetRedacted(m_pInput->GetFileName()), waited.count(),
            m_inputLocalFile ? "drive" : "source", m_readStallsUntold);
  m_readStallToldAt = now;
  m_readStallsUntold = 0;
}

bool CDVDDemuxFFmpeg::IsStreaming() const
{
  if (m_pInput && m_pInput->IsStreaming())
    return true;

  if (m_pFormatContext && m_pFormatContext->iformat)
  {
    auto names = StringUtils::Split(m_pFormatContext->iformat->name, ",");
    return std::ranges::any_of(names,
                               [](const std::string& name)
                               {
                                 return name == "hls" || name == "applehttp" || name == "dash" ||
                                        name == "rtsp" || name == "live_flv";
                               });
  }

  return false;
}

bool CDVDDemuxFFmpeg::Open(const std::shared_ptr<CDVDInputStream>& pInput, bool fileinfo)
{
  const AVInputFormat* iformat = nullptr;
  std::string strFile;
  m_streaminfo = !pInput->IsRealtime() && !m_reopen;
  m_reopen = false;
  m_currentPts = DVD_NOPTS_VALUE;
  m_speed = DVD_PLAYSPEED_NORMAL;
  m_program = UINT_MAX;
  m_seekToKeyFrame = false;

  const AVIOInterruptCB int_cb = { interrupt_cb, this };

  if (!pInput)
    return false;

  m_pInput = pInput;
  strFile = m_pInput->GetFileName();

  // Hades: a read of a local file that waits for its drive (DemuxReadStall.h)
  m_abortRequested = false;
  m_inputLocalFile = CDemuxReadStall::LocalInput(m_pInput->IsStreamType(DVDSTREAM_TYPE_FILE),
                                                 m_pInput->IsStreamType(DVDSTREAM_TYPE_BLURAY) ||
                                                     m_pInput->IsStreamType(DVDSTREAM_TYPE_DVD),
                                                 URIUtils::IsHD(strFile));
  // and a file on a network path, whose read can wait for its source (DemuxReadStall.h)
  m_inputReadsWait = CDemuxReadStall::InputReadsWait(
      m_pInput->IsStreamType(DVDSTREAM_TYPE_FILE),
      m_pInput->IsStreamType(DVDSTREAM_TYPE_BLURAY) || m_pInput->IsStreamType(DVDSTREAM_TYPE_DVD),
      URIUtils::IsHD(strFile));
  m_readStallToldAt.reset();
  m_readStallsUntold = 0;

  if (!m_pInput->GetContent().empty())
  {
    std::string content = m_pInput->GetContent();
    StringUtils::ToLower(content);

    /* check if we can get a hint from content */
    if (content.compare("video/x-vobsub") == 0)
      iformat = av_find_input_format("mpeg");
    else if (content.compare("video/x-dvd-mpeg") == 0)
      iformat = av_find_input_format("mpeg");
    else if (content.compare("video/mp2t") == 0)
      iformat = av_find_input_format("mpegts");
    else if (content.compare("multipart/x-mixed-replace") == 0)
      iformat = av_find_input_format("mjpeg");
  }

  // open the demuxer
  m_pFormatContext  = avformat_alloc_context();
  m_pFormatContext->interrupt_callback = int_cb;

  // try to abort after 30 seconds
  m_timeout.Set(30s);

  CURL url = m_pInput->GetURL();
  if (m_pInput->IsStreamType(DVDSTREAM_TYPE_FFMPEG))
  {
    // special stream type that makes avformat handle file opening
    // allows internal ffmpeg protocols to be used
    AVDictionary* options = GetFFMpegOptionsFromInput();

    int result = -1;
    if (url.IsProtocol("mms"))
    {
      // try mmsh, then mmst
      url.SetProtocol("mmsh");
      url.SetProtocolOptions("");
      result = avformat_open_input(&m_pFormatContext, url.Get().c_str(), iformat, &options);
      if (result < 0)
      {
        url.SetProtocol("mmst");
        strFile = url.Get();
      }
    }
    else if (url.IsProtocol("tcp"))
    {
      // tcp streams cannot handle multiple connection attempts, so exit early on failure
      // rather than falling through to the retry logic below
      result = avformat_open_input(&m_pFormatContext, url.Get().c_str(), iformat, &options);
      if (result < 0)
      {
        CLog::Log(LOGDEBUG, "Error, could not open file {}", CURL::GetRedacted(url.Get()));
        Dispose();
        av_dict_free(&options);
        return false;
      }
      strFile = url.Get();
    }
    else if (url.IsProtocol("udp") || url.IsProtocol("rtp"))
    {
      std::string strURL = url.Get();
      CLog::Log(LOGDEBUG, "CDVDDemuxFFmpeg::Open() UDP/RTP Original URL '{}'", strURL);
      size_t found = strURL.find("://");
      if (found != std::string::npos)
      {
        size_t start = found + 3;
        found = strURL.find('@');

        if (found != std::string::npos && found > start)
        {
          // sourceip found
          std::string strSourceIp = strURL.substr(start, found - start);

          strFile = strURL.substr(0, start);
          strFile += strURL.substr(found);
          if (strFile.back() == '/')
            strFile.pop_back();
          strFile += "?sources=";
          strFile += strSourceIp;
          CLog::Log(LOGDEBUG, "CDVDDemuxFFmpeg::Open() UDP/RTP URL '{}'", strFile);
        }
      }
    }
    if (result < 0)
    {
      // Hades: opened once. It was opened, closed, and opened again with load_all_variants=0: every
      // stream was connected to and probed twice, and every playlist of an HLS stream loaded
      // twice, for the same context. The HLS demuxer of Hades' FFmpeg (ffmpeg-9972) takes
      // load_all_variants=0 with max_bandwidth: of a master playlist, it loads only the variant
      // that HLSSelectProgram() would choose below (the highest resolution, then bandwidth, within
      // the bandwidth setting; 0 is no limit), and the playlists of that variant alone. Other
      // demuxers leave both options in the dictionary.
      const int bandwidthKbps = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
          CSettings::SETTING_NETWORK_BANDWIDTH);
      av_dict_set_int(&options, "load_all_variants", 0, 0);
      av_dict_set_int(&options, "max_bandwidth",
                      bandwidthKbps > 0 ? static_cast<int64_t>(bandwidthKbps) * 1000 : 0, 0);
      // a failed attempt (mmsh, above) freed the context, and the one avformat_open_input() would
      // make has no interrupt callback (the second open gave it one)
      if (!m_pFormatContext)
      {
        m_pFormatContext = avformat_alloc_context();
        m_pFormatContext->interrupt_callback = int_cb;
      }
      int opened = avformat_open_input(&m_pFormatContext, strFile.c_str(), iformat, &options);
      // the one variant of an HLS stream may be broken where the others are not: it is opened
      // again with all of them, as it was before, unless the open was ended (the player stops, or
      // the 30 s are over). Another stream that does not open is not tried again, as before.
      std::string hlsContent = m_pInput->GetContent();
      StringUtils::ToLower(hlsContent);
      const bool mayBeHls = hlsContent.find("mpegurl") != std::string::npos ||
                            URIUtils::HasExtension(url.GetFileName(), ".m3u8|.m3u");
      if (opened < 0 && opened != AVERROR_EXIT && !m_abortRequested && mayBeHls)
      {
        CLog::Log(LOGDEBUG, "CDVDDemuxFFmpeg::Open - {} not opened with one variant: again with all",
                  CURL::GetRedacted(strFile));
        av_dict_free(&options);
        options = GetFFMpegOptionsFromInput();
        m_pFormatContext = avformat_alloc_context();
        m_pFormatContext->interrupt_callback = int_cb;
        opened = avformat_open_input(&m_pFormatContext, strFile.c_str(), iformat, &options);
      }
      if (opened < 0)
      {
        CLog::Log(LOGDEBUG, "Error, could not open file {}", CURL::GetRedacted(strFile));
        Dispose();
        av_dict_free(&options);
        return false;
      }
    }
    av_dict_free(&options);
  }
  else
  {
    bool seekable = true;
    if (m_pInput->Seek(0, DVDSTREAM_SEEK_POSSIBLE) == 0)
    {
      seekable = false;
    }
    int bufferSize = 4096;
    int blockSize = m_pInput->GetBlockSize();

    if (blockSize > 1 && seekable) // non seakable input streams are not supposed to set block size
      bufferSize = blockSize;

#ifdef HAVE_LIBBLURAY
    // Hades: a playlist played directly goes on its own timeline (BlurayTitleTime.h), from
    // where the input has read to now: the position of a packet in what this demuxer reads
    // tells the play item it was read from
    m_blurayTitleInput = nullptr;
    m_blurayReadPos.clear();
    m_blurayTitleTimeMissed = false;
    m_blurayNavigation = false;
    m_blurayPrerollInput = nullptr;
    m_blurayPrerolled = 0;
    m_blurayItemInput = nullptr;
    if (m_pInput->IsStreamType(DVDSTREAM_TYPE_BLURAY))
    {
      const auto bluray = std::dynamic_pointer_cast<CDVDInputStreamBluray>(m_pInput);
      // Hades: the time of each packet on the title's timeline, in both modes (SetBlurayTitleShift())
      if (bluray)
      {
        m_blurayItemInput = bluray.get();
        m_blurayReadBase = bluray->GetReadPos();
      }
      // (with the disc's menus, the input keeps a seamless join only where this demuxer puts
      // the packets on the timeline: BlurayJoin.h)
      if (bluray)
        bluray->SetTimelineReader(m_blurayTitleTimeWanted);
      // Hades: the pictures of a play item before its IN time, which libbluray gives for the
      // ones after them, are marked by the position of their packets (BlurayPreroll.h), whether
      // or not the packets go on the timeline (the base view of a 3D disc does not)
      if (bluray && bluray->HasVideoPreroll())
      {
        m_blurayPrerollInput = bluray.get();
        m_blurayReadBase = bluray->GetReadPos();
      }
      if (bluray && m_blurayTitleTimeWanted)
      {
        m_blurayTitleInput = bluray.get();
        m_blurayReadBase = bluray->GetReadPos();
        // with the disc's menus, only the play items that a seamless join keeps go on the
        // timeline (of the play item this demuxer opens with); the others keep their clock
        m_blurayNavigation = bluray->GetSupportedMenuType() == MenuType::NATIVE;
        if (!m_blurayNavigation)
          CLog::Log(LOGINFO,
                    "CDVDDemuxFFmpeg::Open - the packets of the playlist go on its own timeline "
                    "(from byte {} of the disc's reading)",
                    m_blurayReadBase);
      }
    }
#endif
    unsigned char* buffer = (unsigned char*)av_malloc(bufferSize);
    m_ioContext = avio_alloc_context(buffer, bufferSize, 0, this, dvd_file_read, NULL, dvd_file_seek);

    if (blockSize > 1 && seekable)
      m_ioContext->max_packet_size = bufferSize;

    if (!seekable)
      m_ioContext->seekable = 0;

    std::string content = m_pInput->GetContent();
    StringUtils::ToLower(content);
    if (StringUtils::StartsWith(content, "audio/l16"))
      iformat = av_find_input_format("s16be");

    if (iformat == nullptr)
    {
      // let ffmpeg decide which demuxer we have to open
      av_probe_input_buffer(m_ioContext, &iformat, strFile.c_str(), NULL, 0, 0);

      if (!iformat)
      {
        std::string content = m_pInput->GetContent();

        /* check if we can get a hint from content */
        if (content.compare("audio/aacp") == 0)
          iformat = av_find_input_format("aac");
        else if (content.compare("audio/aac") == 0)
          iformat = av_find_input_format("aac");
        else if (content.compare("video/flv") == 0)
          iformat = av_find_input_format("flv");
        else if (content.compare("video/x-flv") == 0)
          iformat = av_find_input_format("flv");
      }

      if (!iformat)
      {
        CLog::Log(LOGERROR, "{} - error probing input format, {}", __FUNCTION__,
                  CURL::GetRedacted(strFile));
        return false;
      }
      else
      {
        if (iformat->name)
          CLog::Log(LOGDEBUG, "{} - probing detected format [{}]", __FUNCTION__, iformat->name);
        else
          CLog::Log(LOGDEBUG, "{} - probing detected unnamed format", __FUNCTION__);
      }
    }


    m_pFormatContext->pb = m_ioContext;

    AVDictionary* options = NULL;
    // ffmpeg's mpegts demuxer stops after the first PMT by default; force a full scan
    // so the requested program is available to the scoping loop below.
    CVariant earlyProgramProp(pInput->GetProperty("program"));
    if (!earlyProgramProp.isNull())
    {
      av_dict_set(&options, "scan_all_pmts", "1", 0);
    }

    if (iformat->name && (strcmp(iformat->name, "mp3") == 0 || strcmp(iformat->name, "mp2") == 0))
    {
      CLog::Log(LOGDEBUG, "{} - setting usetoc to 0 for accurate VBR MP3 seek", __FUNCTION__);
      av_dict_set(&options, "usetoc", "0", 0);
    }

    if (StringUtils::StartsWith(content, "audio/l16"))
    {
      int channels = 2;
      int samplerate = 44100;
      GetL16Parameters(channels, samplerate);
      av_dict_set_int(&options, "channels", channels, 0);
      av_dict_set_int(&options, "sample_rate", samplerate, 0);
    }

    if (avformat_open_input(&m_pFormatContext, strFile.c_str(), iformat, &options) < 0)
    {
      CLog::Log(LOGERROR, "{} - Error, could not open file {}", __FUNCTION__,
                CURL::GetRedacted(strFile));
      Dispose();
      av_dict_free(&options);
      return false;
    }
    av_dict_free(&options);
  }

  // Avoid detecting framerate if advancedsettings.xml says so
  if (CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoFpsDetect == 0)
      m_pFormatContext->fps_probe_size = 0;

  if (m_pFormatContext->nb_chapters && m_pFormatContext->chapters != nullptr)
  {
    m_chapters = CDVDDemuxUtils::LoadChapters(
        std::span<AVChapter*>{m_pFormatContext->chapters, m_pFormatContext->nb_chapters});
  }

  // analyse very short to speed up mjpeg playback start
  if (iformat && (strcmp(iformat->name, "mjpeg") == 0) && m_ioContext->seekable == 0)
    av_opt_set_int(m_pFormatContext, "analyzeduration", 500000, 0);

  // Some callers hand us an elementary stream the parsers cannot frame. The MVC dependent
  // view of a 3D Blu-ray codes its slices as NAL 20, which the H.264 parser does not treat
  // as a picture start, so it would never find a frame boundary. Fall back to the container
  // framing, which on a Blu-ray is one access unit per PES packet.
  // Hades: ... and only the stream that reads such a clip is taken so, whatever an item says
  // of itself: an item can come from anywhere (an add-on names the properties of what it
  // plays), and no other stream is to change its way through here.
#ifdef HAVE_LIBBLURAY
  const bool noParse = pInput->GetProperty("noparse").asBoolean(false) &&
                       std::dynamic_pointer_cast<CDVDInputStreamBlurayFile>(pInput) != nullptr;
#else
  const bool noParse = false;
#endif
  if (noParse)
  {
    m_pFormatContext->flags |= AVFMT_FLAG_NOPARSE | AVFMT_FLAG_NOFILLIN;

    // Without a parser the container framing is all there is, and the mpegts demuxer hands a
    // PES payload over in pieces of at most max_packet_size (200 KiB by default), only the
    // first of them timestamped. An access unit of the dependent view can be several times
    // that, so let a packet be as large as an access unit.
    av_opt_set_int(m_pFormatContext, "max_packet_size", 8 << 20, AV_OPT_SEARCH_CHILDREN);

    CLog::Log(LOGDEBUG, "{} - parsing disabled, relying on container framing", __FUNCTION__);
  }

  bool skipCreateStreams = false;
  bool isBluray = pInput->IsStreamType(DVDSTREAM_TYPE_BLURAY);

  // increase probesize for mpegts streams only
  if (iformat && strcmp(iformat->name, "mpegts") == 0)
    av_opt_set_int(m_pFormatContext, "probesize", 10000000, 0); // double ffmpeg default

  // this should never happen. Log it to inform about the error.
  if (m_pFormatContext->nb_streams > 0 && m_pFormatContext->streams == nullptr)
  {
    CLog::LogF(LOGERROR, "Detected number of streams is greater than zero but AVStream array is "
                         "empty. Please report this bug.");
  }

  // These codecs need full analysis: HEVC/VVC params break on reopen or a truncated
  // probe; DTS/TrueHD channel and extension detection is unreliable at a short probe.
  bool skipTsOptimization = false;
  bool isMpegTs = iformat && strcmp(iformat->name, "mpegts") == 0;
  bool isMpegTsWithStreams =
      isMpegTs && m_pFormatContext->nb_streams > 0 && m_pFormatContext->streams != nullptr;
  if (isMpegTsWithStreams)
  {
    std::vector<unsigned int> streamIndexesToCheck;
    bool requestedProgramUnresolved = false;
    CVariant programProp(pInput->GetProperty("program"));
    if (!programProp.isNull())
    {
      int wantedProgramNum = static_cast<int>(programProp.asInteger());
      bool foundProgram = false;
      for (unsigned int p = 0; p < m_pFormatContext->nb_programs; p++)
      {
        if (m_pFormatContext->programs[p]->program_num == wantedProgramNum)
        {
          foundProgram = true;
          for (unsigned int j = 0; j < m_pFormatContext->programs[p]->nb_stream_indexes; j++)
            streamIndexesToCheck.push_back(m_pFormatContext->programs[p]->stream_index[j]);
          break;
        }
      }
      // Requested PMT not parsed yet: don't substitute another program's streams.
      if (!foundProgram || streamIndexesToCheck.empty())
        requestedProgramUnresolved = true;
    }
    else
    {
      for (unsigned int i = 0; i < m_pFormatContext->nb_streams; i++)
        streamIndexesToCheck.push_back(i);
    }

    if (requestedProgramUnresolved)
    {
      skipTsOptimization = true;
    }
    else
    {
      static constexpr int kHdAudioStreamTypes[] = {0x82, 0x83, 0x85, 0x86, 0xA2};
      for (unsigned int idx : streamIndexesToCheck)
      {
        const AVCodecParameters* codecpar = m_pFormatContext->streams[idx]->codecpar;
        if (codecpar->codec_id == AV_CODEC_ID_HEVC || codecpar->codec_id == AV_CODEC_ID_VVC ||
            codecpar->codec_id == AV_CODEC_ID_DTS || codecpar->codec_id == AV_CODEC_ID_TRUEHD)
        {
          skipTsOptimization = true;
          break;
        }
        if (codecpar->codec_id == AV_CODEC_ID_NONE && codecpar->codec_type != AVMEDIA_TYPE_VIDEO &&
            std::find(std::begin(kHdAudioStreamTypes), std::end(kHdAudioStreamTypes),
                      static_cast<int>(codecpar->codec_tag)) != std::end(kHdAudioStreamTypes))
        {
          skipTsOptimization = true;
          break;
        }
      }
    }
  }

  // Live/realtime excluded: the full probe would stall playback start by seconds.
  bool forceFullAnalysis = skipTsOptimization && !pInput->IsRealtime();

  // an unparsed stream is excluded too, so that its timestamps keep the plain start time
  // convention its caller has to reason about
  if (isMpegTsWithStreams && !url.IsProtocol("tcp") && !fileinfo && !isBluray && !noParse &&
      !forceFullAnalysis)
  {
    av_opt_set_int(m_pFormatContext, "analyzeduration", 500000, 0);
    m_checkTransportStream = true;
    skipCreateStreams = true;
  }
  else if (noParse)
  {
    // Such a stream cannot be decoded on its own, so analysing it would only spend the whole
    // analysis window failing to and then report that its parameters are unknown - which the
    // caller, who asked for it unparsed, already knows. Take the streams straight from the
    // program map.
    m_streaminfo = false;
  }
  else if (!isMpegTs || forceFullAnalysis)
  {
    m_streaminfo = true;
  }

  // we need to know if this is matroska, avi or sup later
  m_bMatroska = strncmp(m_pFormatContext->iformat->name, "matroska", 8) == 0;	// for "matroska.webm"
  m_bAVI = strcmp(m_pFormatContext->iformat->name, "avi") == 0;
  m_bSup = strcmp(m_pFormatContext->iformat->name, "sup") == 0;

  if (m_streaminfo)
  {
    /* to speed up dvd switches, only analyse very short */
    if (m_pInput->IsStreamType(DVDSTREAM_TYPE_DVD))
      av_opt_set_int(m_pFormatContext, "analyzeduration", 500000, 0);

#ifdef HAVE_LIBBLURAY
    // Hades: the size of the PG streams' plane and the rate of the video, from the disc
    if (isBluray)
      TellBlurayStreams();
#endif

    CLog::Log(LOGDEBUG, "{} - avformat_find_stream_info starting", __FUNCTION__);
    int iErr = avformat_find_stream_info(m_pFormatContext, NULL);
    if (iErr < 0)
    {
      CLog::Log(LOGWARNING, "could not find codec parameters for {}", CURL::GetRedacted(strFile));
      if (m_pInput->IsStreamType(DVDSTREAM_TYPE_DVD) ||
          m_pInput->IsStreamType(DVDSTREAM_TYPE_BLURAY) ||
          (m_pFormatContext->nb_streams == 1 &&
           m_pFormatContext->streams[0]->codecpar->codec_id == AV_CODEC_ID_AC3) ||
          m_checkTransportStream)
      {
        // special case, our codecs can still handle it.
      }
      else
      {
        Dispose();
        return false;
      }
    }
    CLog::Log(LOGDEBUG, "{} - av_find_stream_info finished", __FUNCTION__);

    // print some extra information
    av_dump_format(m_pFormatContext, 0, CURL::GetRedacted(strFile).c_str(), 0);

    if (m_checkTransportStream)
    {
      // make sure we start video with an i-frame
      ResetVideoStreams();
    }
  }
  else if (!noParse)
  {
    m_program = 0;
    m_checkTransportStream = true;
    skipCreateStreams = true;
  }

  // reset any timeout
  m_timeout.SetInfinite();

  // if format can be nonblocking, let's use that
  m_pFormatContext->flags |= AVFMT_FLAG_NONBLOCK;

  // select the correct program if requested
  m_initialProgramNumber = UINT_MAX;
  CVariant programProp(pInput->GetProperty("program"));
  if (!programProp.isNull())
    m_initialProgramNumber = static_cast<int>(programProp.asInteger());

  // The transport stream re-open below skips avformat_find_stream_info(), so put back what the
  // first probe established before the streams are built from it.
  RestoreProbedStreamParameters();

  // in case of mpegts and we have not seen pat/pmt, defer creation of streams
  if (!skipCreateStreams || m_pFormatContext->nb_programs > 0)
  {
    unsigned int nProgram = UINT_MAX;
    if (m_pFormatContext->nb_programs > 0)
    {
      // select the correct program if requested
      if (m_initialProgramNumber != UINT_MAX)
      {
        for (unsigned int i = 0; i < m_pFormatContext->nb_programs; ++i)
        {
          if (m_pFormatContext->programs[i]->program_num == static_cast<int>(m_initialProgramNumber))
          {
            nProgram = i;
            m_initialProgramNumber = UINT_MAX;
            break;
          }
        }
      }
      else if (m_pFormatContext->iformat && strcmp(m_pFormatContext->iformat->name, "hls") == 0)
      {
        nProgram = HLSSelectProgram();
      }
      else
      {
        // skip programs without or empty audio/video streams
        for (unsigned int i = 0; nProgram == UINT_MAX && i < m_pFormatContext->nb_programs; i++)
        {
          for (unsigned int j = 0; j < m_pFormatContext->programs[i]->nb_stream_indexes; j++)
          {
            int idx = m_pFormatContext->programs[i]->stream_index[j];
            AVStream* st = m_pFormatContext->streams[idx];
            // Related to https://patchwork.ffmpeg.org/project/ffmpeg/patch/20210429143825.53040-1-jamrial@gmail.com/
            // has been replaced with AVSTREAM_EVENT_FLAG_NEW_PACKETS.
            if ((st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO &&
                 (st->event_flags & AVSTREAM_EVENT_FLAG_NEW_PACKETS)) ||
                (st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && st->codecpar->sample_rate > 0))
            {
              nProgram = i;
              break;
            }
          }
        }
      }
    }
    CreateStreams(nProgram);
  }

  m_newProgram = m_program;

  // allow IsProgramChange to return true
  if (skipCreateStreams && GetNrOfStreams() == 0)
    m_program = 0;

  m_displayTime = 0;
  m_dtsAtDisplayTime = DVD_NOPTS_VALUE;
  m_startTime = 0;
  m_seekStream = -1;

  // Hades: the jumps of the times of a transport or program stream, found in the pass that probes it (not in
  // the re-open of a transport stream below), before anything is read from it
  if (m_streaminfo)
    ScanTimeline();

  if (m_checkTransportStream && m_streaminfo)
  {
    int64_t duration = m_pFormatContext->duration;
    SaveProbedStreamParameters();
    std::shared_ptr<CDVDInputStream> pInputStream = m_pInput;
    Dispose();
    m_reopen = true;
    const bool opened = Open(pInputStream, false);
    ClearProbedStreamParameters();
    if (!opened)
      return false;
    m_pFormatContext->duration = duration;
  }

  // Hades: soft telecine in the MPEG-2 video of a file, from the flags of its first pictures
  if (!fileinfo)
    PrefetchForSoftTelecine();

#ifdef HAVE_DVBRIDGE
  // Hades: the picture twice, as Dolby Vision and as HDR10+: the stream that plays
  if (!fileinfo)
    ChooseHdrStream();
#endif

  // Hades: HEVC that only its picture timing could make interlaced, from its first access units
  // (after the two above, whose reads ahead it goes on from)
  if (!fileinfo)
    PrefetchForPictureTiming();

  // Hades: the editions of a Matroska file (ffmpeg-9940), for the cuts of the one chosen before
  // playback (VideoPlayer); kodi.log says what there is
  m_mkvEditions = {};
  AVDictionary* editions = nullptr;
  if (av_opt_get_dict_val(m_pFormatContext, "editions", AV_OPT_SEARCH_CHILDREN, &editions) >= 0 &&
      editions)
  {
    m_mkvEditions = MKV_EDITIONS::Parse(
        [editions](const char* key) -> const char*
        {
          const AVDictionaryEntry* e = av_dict_get(editions, key, nullptr, AV_DICT_MATCH_CASE);
          return e ? e->value : nullptr;
        });
    for (const std::string& line : MKV_EDITIONS::Describe(m_mkvEditions, GetStreamLength()))
      CLog::Log(LOGINFO, "MKV editions: {}", line);
  }
  av_dict_free(&editions);

  return true;
}

void CDVDDemuxFFmpeg::Dispose()
{
  m_pkt.result = -1;
  av_packet_unref(&m_pkt.pkt);
  ClearPrefetched();
  m_discSoftTelecineGeneration = 0xFFFFFFFFu;
  m_discStream = {};
#ifdef HAVE_DVBRIDGE
  ReportDVLayers();
  m_dvMerge.Restart();
  m_dvOffsetLines = 0;
  m_dvBaseIndex = -1;
  m_dvEnhancementIndex = -1;
  m_dvVerified = true;
  m_dvProbed.clear();
  m_dvDualProbed.clear();
  m_dvPromoted.clear();
  m_dvFromHdr10Plus.clear();
  m_dvHdrBefore.clear();
  m_dvMeasured.clear();
  m_dvMeasuredHlg.clear();
  m_hlgIneligibleTold.clear();
  m_dvWithoutStatistics.clear(); // (Hades: as the other maps of ProbeHdr10Plus())
  m_dvNotJoined.clear();
#endif

  if (m_pFormatContext)
  {
    if (m_ioContext && m_pFormatContext->pb && m_pFormatContext->pb != m_ioContext)
    {
      CLog::Log(LOGWARNING, "CDVDDemuxFFmpeg::Dispose - demuxer changed our byte context behind our back, possible memleak");
      m_ioContext = m_pFormatContext->pb;
    }
    avformat_close_input(&m_pFormatContext);
  }

  if (m_ioContext)
  {
    av_free(m_ioContext->buffer);
    av_free(m_ioContext);
  }

  m_ioContext = NULL;
  m_pFormatContext = NULL;
  m_speed = DVD_PLAYSPEED_NORMAL;

  DisposeStreams();

  m_pInput = NULL;
}

bool CDVDDemuxFFmpeg::Reset()
{
  std::shared_ptr<CDVDInputStream> pInputStream = m_pInput;
  Dispose();
  return Open(pInputStream, false);
}

void CDVDDemuxFFmpeg::Flush()
{
  if (m_pFormatContext)
  {
    if (m_pFormatContext->pb)
      avio_flush(m_pFormatContext->pb);
    avformat_flush(m_pFormatContext);
  }

  m_currentPts = DVD_NOPTS_VALUE;

  m_pkt.result = -1;
  av_packet_unref(&m_pkt.pkt);
#ifdef HAVE_DVBRIDGE
  m_dvMerge.Clear();
#endif

  ClearPrefetched();
  m_displayTime = 0;
  m_dtsAtDisplayTime = DVD_NOPTS_VALUE;
  m_seekToKeyFrame = false;
#ifdef HAVE_LIBBLURAY
  m_blurayReadPos.clear();
#endif

  if (m_offsetMetadata)
    m_offsetMetadata->Flush();
}

void CDVDDemuxFFmpeg::Abort()
{
  m_abortRequested = true;
  m_timeout.SetExpired();
}

void CDVDDemuxFFmpeg::SetSpeed(int iSpeed)
{
  if (!m_pFormatContext)
    return;

  if (m_speed == iSpeed)
    return;

  if (m_speed != DVD_PLAYSPEED_PAUSE && iSpeed == DVD_PLAYSPEED_PAUSE)
    av_read_pause(m_pFormatContext);
  else if (m_speed == DVD_PLAYSPEED_PAUSE && iSpeed != DVD_PLAYSPEED_PAUSE)
    av_read_play(m_pFormatContext);
  m_speed = iSpeed;

  int maxSmoothFF = 4;
  if (auto comp = CServiceBroker::GetSettingsComponent(); comp != nullptr)
    if (auto settings = comp->GetSettings(); settings != nullptr)
      maxSmoothFF = settings->GetInt(CSettings::SETTING_VIDEOPLAYER_MAX_SMOOTH_FF_SPEED);

  AVDiscard discard = AVDISCARD_NONE;
  if (m_speed > maxSmoothFF * DVD_PLAYSPEED_NORMAL)
    discard = AVDISCARD_NONKEY;
  else if (m_speed > 2 * DVD_PLAYSPEED_NORMAL)
    discard = AVDISCARD_BIDIR;
  else if (m_speed < DVD_PLAYSPEED_PAUSE)
    discard = AVDISCARD_NONKEY;


  for(unsigned int i = 0; i < m_pFormatContext->nb_streams; i++)
  {
    if (m_pFormatContext->streams[i])
    {
      if (m_pFormatContext->streams[i]->discard != AVDISCARD_ALL)
        m_pFormatContext->streams[i]->discard = discard;
    }
  }
}

AVDictionary* CDVDDemuxFFmpeg::GetFFMpegOptionsFromInput()
{
  const std::shared_ptr<CDVDInputStreamFFmpeg> input =
    std::dynamic_pointer_cast<CDVDInputStreamFFmpeg>(m_pInput);

  CURL url = m_pInput->GetURL();
  AVDictionary* options = nullptr;

  // For a local file we need the following protocol whitelist
  if (url.GetProtocol().empty() || url.IsProtocol("file"))
    av_dict_set(&options, "protocol_whitelist", "file,http,https,tcp,tls,crypto", 0);

  if (url.IsProtocol("http") || url.IsProtocol("https"))
  {
    std::map<std::string, std::string> protocolOptions;
    url.GetProtocolOptions(protocolOptions);
    std::string headers;
    bool hasUserAgent = false;
    bool hasCookies = false;
    for(std::map<std::string, std::string>::const_iterator it = protocolOptions.begin(); it != protocolOptions.end(); ++it)
    {
      std::string name = it->first;
      StringUtils::ToLower(name);
      const std::string &value = it->second;

      // set any of these ffmpeg options
      if (name == "seekable" || name == "reconnect" || name == "reconnect_at_eof" ||
          name == "reconnect_streamed" || name == "reconnect_delay_max" ||
          name == "icy" || name == "icy_metadata_headers" || name == "icy_metadata_packet")
      {
        CLog::Log(LOGDEBUG,
                  "CDVDDemuxFFmpeg::GetFFMpegOptionsFromInput() adding ffmpeg option '{}: {}'",
                  it->first, value);
        av_dict_set(&options, name.c_str(), value.c_str(), 0);
      }
      // map some standard http headers to the ffmpeg related options
      else if (name == "user-agent")
      {
        av_dict_set(&options, "user_agent", value.c_str(), 0);
        CLog::Log(
            LOGDEBUG,
            "CDVDDemuxFFmpeg::GetFFMpegOptionsFromInput() adding ffmpeg option 'user_agent: {}'",
            value);
        hasUserAgent = true;
      }
      else if (name == "cookies")
      {
        // in the plural option expect multiple Set-Cookie values. They are passed \n delimited to FFMPEG
        av_dict_set(&options, "cookies", value.c_str(), 0);
        // (Hades: the cookies of an account never in the log, KODI::UTILS::LOG_PRIVACY)
        CLog::Log(LOGDEBUG,
                  "CDVDDemuxFFmpeg::GetFFMpegOptionsFromInput() adding ffmpeg option 'cookies: {}'",
                  KODI::UTILS::LOG_PRIVACY::ValueForLog(name, value));
        hasCookies = true;
      }
      else if (name == "cookie")
      {
        CLog::Log(
            LOGDEBUG,
            "CDVDDemuxFFmpeg::GetFFMpegOptionsFromInput() adding ffmpeg header value 'cookie: {}'",
            KODI::UTILS::LOG_PRIVACY::ValueForLog(name, value));
        headers.append(it->first).append(": ").append(value).append("\r\n");
        hasCookies = true;
      }
      // other standard headers (see https://en.wikipedia.org/wiki/List_of_HTTP_header_fields) are appended as actual headers
      else if (name == "accept" || name == "accept-language" || name == "accept-datetime" ||
               name == "authorization" || name == "cache-control" || name == "connection" || name == "content-md5" ||
               name == "date" || name == "expect" || name == "forwarded" || name == "from" || name == "if-match" ||
               name == "if-modified-since" || name == "if-none-match" || name == "if-range" || name == "if-unmodified-since" ||
               name == "max-forwards" || name == "origin" || name == "pragma" || name == "range" || name == "referer" ||
               name == "te" || name == "upgrade" || name == "via" || name == "warning" || name == "x-requested-with" ||
               name == "dnt" || name == "x-forwarded-for" || name == "x-forwarded-host" || name == "x-forwarded-proto" ||
               name == "front-end-https" || name == "x-http-method-override" || name == "x-att-deviceid" ||
               name == "x-wap-profile" || name == "x-uidh" || name == "x-csrf-token" || name == "x-request-id" ||
               name == "x-correlation-id")
      {
        // Hades: the value only of a header that cannot be a secret or say who someone is: not of
        // Authorization, X-CSRF-Token, X-Forwarded-For, From, Referer... (LOG_PRIVACY)
        CLog::Log(LOGDEBUG,
                  "CDVDDemuxFFmpeg::GetFFMpegOptionsFromInput() adding custom header option '{}: {}'",
                  it->first, KODI::UTILS::LOG_PRIVACY::ValueForLog(name, value));
        headers.append(it->first).append(": ").append(value).append("\r\n");
      }
      // Any other headers that need to be sent would be user defined and should be prefixed
      // by a `!`. We mask these values so we don't log anything we shouldn't
      else if (!name.empty() && name[0] == '!')
      {
        CLog::Log(LOGDEBUG,
                  "CDVDDemuxFFmpeg::GetFFMpegOptionsFromInput() adding user custom header option "
                  "'{}: ***********'",
                  it->first);
        headers.append(it->first.substr(1)).append(": ").append(value).append("\r\n");
      }
      // for everything else we ignore the headers options if not specified above
      else
      {
        CLog::Log(LOGDEBUG,
                  "CDVDDemuxFFmpeg::GetFFMpegOptionsFromInput() ignoring header option '{}'",
                  it->first);
      }
    }
    if (!hasUserAgent)
    {
      // set default xbmc user-agent (Hades: in full or minimal as the user chose it)
      av_dict_set(&options, "user_agent", CSysInfo::GetUserAgent().c_str(), 0);
    }

    if (!headers.empty())
      av_dict_set(&options, "headers", headers.c_str(), 0);

    if (!hasCookies)
    {
      std::string cookies;
      if (XFILE::CCurlFile::GetCookies(url, cookies))
        av_dict_set(&options, "cookies", cookies.c_str(), 0);
    }
  }

  if (input)
  {
    const std::string host = input->GetProxyHost();
    if (!host.empty() && input->GetProxyType() == "http")
    {
      std::ostringstream urlStream;

      const uint16_t port = input->GetProxyPort();
      const std::string user = input->GetProxyUser();
      const std::string password = input->GetProxyPassword();

      urlStream << "http://";

      if (!user.empty()) {
        urlStream << user;
        if (!password.empty())
          urlStream << ":" << password;
        urlStream << "@";
      }

      urlStream << host << ':' << port;

      av_dict_set(&options, "http_proxy", urlStream.str().c_str(), 0);
    }

    // rtsp options
    if (url.IsProtocol("rtsp"))
    {
      CVariant transportProp{m_pInput->GetProperty("rtsp_transport")};
      if (!transportProp.isNull() &&
          (transportProp == "tcp" || transportProp == "udp" || transportProp == "udp_multicast"))
      {
        CLog::LogF(LOGDEBUG, "Forcing rtsp transport protocol to '{}'", transportProp.asString());
        av_dict_set(&options, "rtsp_transport", transportProp.asString().c_str(), 0);
      }
    }

    // rtmp options
    if (url.IsProtocol("rtmp")  || url.IsProtocol("rtmpt")  ||
        url.IsProtocol("rtmpe") || url.IsProtocol("rtmpte") ||
        url.IsProtocol("rtmps"))
    {
      static const std::map<std::string,std::string> optionmap =
      {{{"SWFPlayer", "rtmp_swfurl"},
        {"swfplayer", "rtmp_swfurl"},
        {"PageURL", "rtmp_pageurl"},
        {"pageurl", "rtmp_pageurl"},
        {"PlayPath", "rtmp_playpath"},
        {"playpath", "rtmp_playpath"},
        {"TcUrl",    "rtmp_tcurl"},
        {"tcurl",    "rtmp_tcurl"},
        {"IsLive",   "rtmp_live"},
        {"islive",   "rtmp_live"},
        {"swfurl",   "rtmp_swfurl"},
        {"swfvfy",   "rtmp_swfverify"},
      }};

      for (const auto& it : optionmap)
      {
        if (input->GetItem().HasProperty(it.first))
        {
          av_dict_set(&options, it.second.c_str(),
                      input->GetItem().GetProperty(it.first).asString().c_str(),0);
        }
      }

      CURL tmpUrl = url;
      std::vector<std::string> opts = StringUtils::Split(tmpUrl.Get(), " ");
      if (opts.size() > 1) // inline rtmp options
      {
        std::string swfurl;
        bool swfvfy=false;
        for (size_t i = 1; i < opts.size(); ++i)
        {
          std::vector<std::string> value = StringUtils::Split(opts[i], "=", 2);
          StringUtils::ToLower(value[0]);
          auto it = optionmap.find(value[0]);
          if (it != optionmap.end())
          {
            if (value[0] == "swfurl" || value[0] == "SWFPlayer")
              swfurl = value[1];
            if (value[0] == "swfvfy" && (value[1] == "true" || value[1] == "1"))
              swfvfy = true;
            else
              av_dict_set(&options, it->second.c_str(), value[1].c_str(), 0);
          }
          if (swfvfy)
            av_dict_set(&options, "rtmp_swfverify", swfurl.c_str(), 0);
        }
        tmpUrl = CURL(opts.front());
      }
    }
  }

  return options;
}

double CDVDDemuxFFmpeg::ConvertTimestamp(int64_t pts, int den, int num)
{
  if (pts == (int64_t)AV_NOPTS_VALUE)
    return DVD_NOPTS_VALUE;

  // do calculations in floats as they can easily overflow otherwise
  // we don't care for having a completely exact timestamp anyway
  double timestamp = (double)pts * num / den;
  double starttime = 0.0;

  const std::shared_ptr<CDVDInputStream::IMenus> menuInterface =
      std::dynamic_pointer_cast<CDVDInputStream::IMenus>(m_pInput);
  if ((!menuInterface || menuInterface->GetSupportedMenuType() != MenuType::NATIVE) &&
      m_pFormatContext->start_time != static_cast<int64_t>(AV_NOPTS_VALUE))
  {
    starttime = static_cast<double>(m_pFormatContext->start_time) / AV_TIME_BASE;
  }

  if (m_checkTransportStream)
    starttime = m_startTime;

  if (!m_bSup)
  {
    if (timestamp > starttime || m_checkTransportStream)
      timestamp -= starttime;
    // allow for largest possible difference in pts and dts for a single packet
    else if (timestamp + 0.5 > starttime)
      timestamp = 0;
  }

  return timestamp * DVD_TIME_BASE;
}

#ifdef HAVE_DVBRIDGE
// Dolby Vision profile 7 can come in two video tracks, which libavformat puts in a stream group:
// the transport stream of a UHD Blu-ray, Matroska files that keep its two tracks, and MP4 files
// with the dual-track carriage of Dolby's specification. Without this the player opens
// the first one, the base layer, and plays HDR10. Called while the streams are made, when the
// program that plays is known and before its streams are added.
void CDVDDemuxFFmpeg::FindDVLayers()
{
  using Result = CDVLayerMerge::Layers::Result;
  using Container = CDVLayerMerge::Container;
  const CDVLayerMerge::Layers layers = CDVLayerMerge::Find(m_pFormatContext, m_program);

  if (layers.result == Result::FRAMING)
    CLog::Log(LOGINFO,
              "CDVDDemuxFFmpeg: Dolby Vision profile 7 in two video tracks (streams {} and {}) "
              "whose units are not framed as the container frames them (a length of {} and of {} "
              "bytes before each unit, 0 for start codes; a transport stream has start codes, MP4 "
              "and Matroska lengths): not joined, the base layer plays alone",
              layers.base, layers.enhancement, layers.baseLengthSize,
              layers.enhancementLengthSize);
  else if (layers.result == Result::WRONG_SIZE)
  {
    // (Hades: two tracks of the same size are two whole pictures: CDVLayerMerge::WrongSizeReason())
    const AVCodecParameters* b = m_pFormatContext->streams[layers.base]->codecpar;
    const AVCodecParameters* e = m_pFormatContext->streams[layers.enhancement]->codecpar;
    CLog::Log(LOGINFO, "{}",
              CDVLayerMerge::WrongSizeReason(layers.base, layers.enhancement, b->width, b->height,
                                             e->width, e->height));
  }
  else if (layers.result == Result::NONE)
    LogDVNotJoined(layers.reason);

  const bool joined = layers.result == Result::JOINED;
  const int base = joined ? layers.base : -1;
  const int enhancement = joined ? layers.enhancement : -1;

  // the same pair as before (the streams are made again, a program change): what waits stays
  if (base == m_dvBaseIndex && enhancement == m_dvEnhancementIndex)
  {
    if (joined)
    {
      // more may be known of it by now (the size, the frame rate)
      m_dvMerge.Configure(layers);
      // (Hades: the record of a pair of RPUs alone stays that)
      m_dvRecord = m_dvMerge.Record();
    }
    return;
  }

  ReportDVLayers();
  m_dvMerge.Restart();
  m_dvOffsetLines = 0;
  m_dvBaseIndex = base;
  m_dvEnhancementIndex = enhancement;
  m_dvRecord = layers.record;
  m_dvVerified = !joined || layers.verified;
  if (!joined)
    return;

  m_dvMerge.Configure(layers);
  if (!layers.verified)
  {
    CLog::Log(LOGINFO,
              "CDVDDemuxFFmpeg: two HEVC tracks of {} that nothing groups, stream {} of the size "
              "of a Dolby Vision enhancement layer for stream {} ({}): a Dolby Vision pair only "
              "if the first packets of stream {} have an RPU and the ones of stream {} none",
              layers.container == Container::TRANSPORT_STREAM
                  ? "a transport stream at the stream numbers of a disc (0x1011, 0x1015)"
                  : "Matroska",
              enhancement, base,
              layers.described ? "a Dolby Vision record on the second one only"
                               : "no Dolby Vision record",
              enhancement, base);
    return;
  }
  const char* how = "a Blu-ray stream, by its stream numbers";
  if (layers.container == Container::MP4)
    how = "MP4, by the reference and the Dolby Vision record of the enhancement track; units "
          "with their lengths";
  else if (layers.container == Container::MATROSKA)
    how = "Matroska, by the Dolby Vision record of the enhancement track; units with their "
          "lengths, decoding times made from the presentation times";
  else if (layers.described)
    how = "Dolby Vision descriptor";
  CLog::Log(LOGINFO,
            "CDVDDemuxFFmpeg: Dolby Vision profile 7 in two video tracks ({}): the enhancement "
            "layer and the RPU of stream {} are joined to the base layer of stream {}",
            how, enhancement, base);
}

// After the streams are made: the enhancement layer is no stream of the player, but its packets
// are needed.
void CDVDDemuxFFmpeg::KeepDVLayers()
{
  if (m_dvBaseIndex < 0)
    return;

  if (!GetStream(m_dvBaseIndex))
  {
    // the base layer did not become a stream of the player
    m_dvMerge.Clear();
    m_dvBaseIndex = -1;
    m_dvEnhancementIndex = -1;
    return;
  }
  m_pFormatContext->streams[m_dvEnhancementIndex]->discard = AVDISCARD_NONE;
}

void CDVDDemuxFFmpeg::CheckDVLayers()
{
  using Verification = CDVLayerMerge::Verification;
  if (m_dvBaseIndex < 0 || m_dvVerified)
    return;

  const Verification verification = m_dvMerge.GetVerification();
  if (verification == Verification::VERIFIED)
  {
    m_dvVerified = true;
    // Hades: the RPUs of the second track may use no enhancement layer (CDVLayerMerge::
    // Verification): its pictures are then not joined, and the first track becomes profile 8.1
    m_dvRecord = m_dvMerge.Record();
    if (m_dvMerge.RpuOnly())
      CLog::Log(LOGINFO,
                "CDVDDemuxFFmpeg: the RPUs of stream {} use no enhancement layer (their residual "
                "is disabled: profile 8), and stream {} has none: only the RPUs of stream {} are "
                "joined to stream {}, which is Dolby Vision profile 8.1 from here on; the pictures "
                "of stream {} are not joined (they are no enhancement layer, and no RPU uses them)",
                m_dvEnhancementIndex, m_dvBaseIndex, m_dvEnhancementIndex, m_dvBaseIndex,
                m_dvEnhancementIndex);
    else
      CLog::Log(LOGINFO,
                "CDVDDemuxFFmpeg: stream {} has the RPUs of a Dolby Vision enhancement layer and "
                "stream {} none: they are a pair, and stream {} is Dolby Vision profile 7 from "
                "here on",
                m_dvEnhancementIndex, m_dvBaseIndex, m_dvBaseIndex);
    if (CDemuxStream* stream = GetStream(m_dvBaseIndex))
      PromoteDolbyVision(stream, m_dvRecord,
                         m_dvRecord.el_present_flag
                             ? m_pFormatContext->streams[m_dvEnhancementIndex]->codecpar
                             : nullptr);
  }
  else if (verification == Verification::REFUSED)
  {
    if (m_dvEnhancementIndex >= 0)
      CLog::Log(LOGINFO,
                "CDVDDemuxFFmpeg: streams {} and {} are no Dolby Vision pair ({}): two streams, "
                "as they were",
                m_dvBaseIndex, m_dvEnhancementIndex, m_dvMerge.Refusal());
    // the second track becomes a stream with its next packet (AddStream())
    m_dvEnhancementIndex = -1;
    // what waited goes out first
    if (m_dvMerge.Empty())
      m_dvBaseIndex = -1;
  }
}

void CDVDDemuxFFmpeg::PromoteDolbyVision(CDemuxStream* stream,
                                        const AVDOVIDecoderConfigurationRecord& record,
                                        const AVCodecParameters* enhancement)
{
  auto* video = dynamic_cast<CDemuxStreamVideo*>(stream);
  if (!video)
    return;
  video->hdr_type = StreamHdrType::HDR_TYPE_DOLBYVISION;
  video->dovi = record;
  if (enhancement &&
      CDVLayerMerge::IsConfigurationRecord(enhancement->extradata, enhancement->extradata_size))
    video->doviELConfig = FFmpegExtraData(enhancement->extradata, enhancement->extradata_size);
  // VideoPlayer opens the codec of the stream again with what it is now (CheckStreamChanges())
  video->changes++;
}

void CDVDDemuxFFmpeg::FindLateDVLayers(int streamIdx)
{
  if (m_dvBaseIndex >= 0 || streamIdx < 0 ||
      static_cast<unsigned int>(streamIdx) >= m_pFormatContext->nb_streams)
    return;
  bool grouped = false;
  for (unsigned int i = 0; i < m_pFormatContext->nb_stream_groups && !grouped; ++i)
  {
    const AVStreamGroup* group = m_pFormatContext->stream_groups[i];
    if (!group || group->type != AV_STREAM_GROUP_PARAMS_DOLBY_VISION)
      continue;
    for (unsigned int j = 0; j < KODI::STREAMGROUP::Size(group); ++j)
    {
      const AVStream* member = KODI::STREAMGROUP::Stream(group, j);
      grouped |= member && member->index == streamIdx;
    }
  }
  if (!grouped)
    return;

  FindDVLayers();
  KeepDVLayers();
  if (m_dvBaseIndex < 0 || !m_dvVerified)
    return;
  CLog::Log(LOGINFO,
            "CDVDDemuxFFmpeg: stream {} of the Dolby Vision group is known as HEVC only now: "
            "stream {} is Dolby Vision profile 7 from here on",
            streamIdx, m_dvBaseIndex);
  if (CDemuxStream* base = GetStream(m_dvBaseIndex))
    PromoteDolbyVision(base, m_dvRecord, m_pFormatContext->streams[m_dvEnhancementIndex]->codecpar);
}

void CDVDDemuxFFmpeg::LogDVNotJoined(const char* reason)
{
  if (!reason || !*reason)
    return;
  unsigned int hevc = 0;
  for (unsigned int i = 0; i < m_pFormatContext->nb_streams; ++i)
  {
    const AVCodecParameters* par = m_pFormatContext->streams[i]->codecpar;
    hevc += par->codec_type == AVMEDIA_TYPE_VIDEO && par->codec_id == AV_CODEC_ID_HEVC &&
            !(m_pFormatContext->streams[i]->disposition & AV_DISPOSITION_ATTACHED_PIC);
  }
  bool group = false;
  for (unsigned int i = 0; i < m_pFormatContext->nb_stream_groups; ++i)
    group |= m_pFormatContext->stream_groups[i] &&
             m_pFormatContext->stream_groups[i]->type == AV_STREAM_GROUP_PARAMS_DOLBY_VISION;
  if (hevc < 2 && !group)
    return;

  // each track that may be a layer: HEVC video, one with a Dolby Vision record, one of a group
  const bool ts = strcmp(m_pFormatContext->iformat->name, "mpegts") == 0;
  std::string tracks;
  for (unsigned int i = 0; i < m_pFormatContext->nb_streams; ++i)
  {
    const AVStream* st = m_pFormatContext->streams[i];
    const AVCodecParameters* par = st->codecpar;
    const AVPacketSideData* sd =
        av_packet_side_data_get(par->coded_side_data, par->nb_coded_side_data,
                                AV_PKT_DATA_DOVI_CONF);
    const auto* record = sd && sd->size >= sizeof(AVDOVIDecoderConfigurationRecord)
                             ? reinterpret_cast<const AVDOVIDecoderConfigurationRecord*>(sd->data)
                             : nullptr;
    bool inGroup = false;
    for (unsigned int g = 0; g < m_pFormatContext->nb_stream_groups; ++g)
    {
      const AVStreamGroup* sg = m_pFormatContext->stream_groups[g];
      if (sg && sg->type == AV_STREAM_GROUP_PARAMS_DOLBY_VISION)
        for (unsigned int j = 0; j < KODI::STREAMGROUP::Size(sg); ++j)
          inGroup |= KODI::STREAMGROUP::Stream(sg, j) == st;
    }
    const bool video = par->codec_type == AVMEDIA_TYPE_VIDEO && par->codec_id == AV_CODEC_ID_HEVC;
    if (!video && !record && !inGroup)
      continue;
    char tag[AV_FOURCC_MAX_STRING_SIZE] = {};
    av_fourcc_make_string(tag, par->codec_tag);
    const int lengthSize = CDVLayerMerge::LengthSize(par);
    std::string line = StringUtils::Format(
        "{}stream {} ({} {}): {} {}, {}x{}, tag {}, {}", tracks.empty() ? "" : "; ", i,
        ts ? "PID" : "track", ts ? StringUtils::Format("0x{:x}", st->id) : std::to_string(st->id),
        av_get_media_type_string(par->codec_type) ? av_get_media_type_string(par->codec_type)
                                                  : "unknown",
        avcodec_get_name(par->codec_id), par->width, par->height, tag,
        lengthSize ? StringUtils::Format("units with {}-byte lengths", lengthSize)
                   : std::string("start codes"));
    if (record)
      line += StringUtils::Format(", Dolby Vision record: profile {} level {}, RPU {}, enhancement "
                                  "layer {}, base layer {}, compatibility {}",
                                  record->dv_profile, record->dv_level, record->rpu_present_flag,
                                  record->el_present_flag, record->bl_present_flag,
                                  record->dv_bl_signal_compatibility_id);
    else
      line += ", no Dolby Vision record";
    if (inGroup)
      line += ", in a Dolby Vision group of libavformat";
    if (st->disposition & AV_DISPOSITION_ATTACHED_PIC)
      line += ", an attached picture";
    tracks += line;
  }
  const std::string message = StringUtils::Format(
      "CDVDDemuxFFmpeg: video tracks not joined as Dolby Vision in two tracks ({}): {}", reason,
      tracks);
  if (message == m_dvNotJoined)
    return;
  m_dvNotJoined = message;
  CLog::Log(LOGINFO, "{}", message);
}

// A HEVC stream that no Dolby Vision record declares, and whose first packets bring an RPU: the
// RPU says what it is (CDVLayerMerge::RecordFromRpu()), and only what can be told for sure makes
// it Dolby Vision. A stream without one stays as it is: nothing of it changes. (Hades: an AV1 stream
// the same, from the RPU of its ITU-T T.35 metadata of Dolby: profile 10, RecordFromAv1Rpu())
void CDVDDemuxFFmpeg::ProbeDolbyVision(CDemuxStream* stream,
                                       int streamIdx,
                                       const uint8_t* data,
                                       int size)
{
  // the packets of a stream that are looked at
  static constexpr unsigned int PROBED_PACKETS = 48;

  // Hades: HDR10+ metadata of its own in a Dolby Vision stream (also the base track of two)
  ProbeDualHdr10Plus(stream, streamIdx, data, size);
  if (!stream || stream->type != StreamType::VIDEO || !CDVHdr10Plus::Reads(stream->codec) ||
      streamIdx == m_dvBaseIndex || streamIdx == m_dvEnhancementIndex || !data || size <= 0)
    return;
  unsigned int& probed = m_dvProbed[streamIdx];
  if (probed >= PROBED_PACKETS)
    return;
  auto* video = static_cast<CDemuxStreamVideo*>(stream);
  // (Hades: a stream measured as Dolby Vision is looked at as it was before)
  const bool measured = m_dvMeasured.count(streamIdx) != 0;
  if ((video->hdr_type == StreamHdrType::HDR_TYPE_DOLBYVISION || video->dovi.dv_profile) && !measured)
  {
    probed = PROBED_PACKETS;
    return;
  }
  ++probed;

  const AVStream* avStream = m_pFormatContext->streams[streamIdx];
  // Hades: of an AV1 stream, the RPU of its ITU-T T.35 metadata of Dolby, in the EMDF container in
  // which FFmpeg's AV1 decoders read it. One that cannot be read leaves the stream as it is: it is
  // then neither measured nor made Dolby Vision from its HDR10+ metadata
  // (CDVHdr10Plus::AccessUnit::dolbyVision)
  const bool av1 = stream->codec == AV_CODEC_ID_AV1;
  dvbridge_rpu_probe probe{};
  if (av1)
  {
    const KODI::UTILS::AV1::Payload rpu =
        KODI::UTILS::AV1::DolbyVisionRpuPayload(data, static_cast<size_t>(size));
    dvbridge_rpu_probe_av1(rpu.data, rpu.size, &probe);
  }
  else
    dvbridge_rpu_probe_packet(data, static_cast<size_t>(size),
                              CDVLayerMerge::LengthSize(avStream->codecpar), &probe);
  if (!probe.rpu)
  {
    // Hades: or its HDR10+ metadata are sent as Dolby Vision, or it is measured
    ProbeHdr10Plus(stream, streamIdx, data, size, probed, PROBED_PACKETS);
    return;
  }
  probed = PROBED_PACKETS;
  if (measured)
    UnmakeMeasured(stream, streamIdx, "its packets have Dolby Vision RPUs");

  AVRational rate = av_guess_frame_rate(m_pFormatContext, const_cast<AVStream*>(avStream), nullptr);
  AVDOVIDecoderConfigurationRecord record{};
  if (!(av1 ? CDVLayerMerge::RecordFromAv1Rpu(probe, avStream->codecpar, rate, record)
            : CDVLayerMerge::RecordFromRpu(probe, avStream->codecpar, rate, record)))
  {
    CLog::Log(LOGINFO,
              "CDVDDemuxFFmpeg: stream {} has Dolby Vision RPUs but no Dolby Vision record, and "
              "they do not say for sure what it is (RPU profile {}, {} enhancement layer, a "
              "guess of profile {}{}): it plays as it is",
              streamIdx, probe.rpu_profile, probe.layer ? "with an" : "no", probe.profile,
              av1 ? " of HEVC, in AV1" : "");
    return;
  }
  CLog::Log(LOGINFO,
            "CDVDDemuxFFmpeg: stream {} has Dolby Vision RPUs but no Dolby Vision record: it is "
            "Dolby Vision profile {} ({} enhancement layer, base layer compatibility {}) from "
            "here on",
            streamIdx, record.dv_profile, record.el_present_flag ? "with an" : "no",
            record.dv_bl_signal_compatibility_id);
  m_dvPromoted[streamIdx] = record;
  PromoteDolbyVision(stream, record, nullptr);
}

// Hades: a stream with Dolby Vision of its own (its record, or its RPUs; not measured, nor made from HDR10+)
// whose access units carry HDR10+ metadata of their own too (CDVHdr10Plus::Read(): the SEI of ITU-T T.35 for
// SMPTE ST 2094-40), looked for in its first packets. Which of the two it is sent with is decided when they
// are first found (DVBRIDGE::DualHdr10PlusFound(): videoscreen.hadesdualhdr, the output chosen for the
// video, the display), and again when the user chooses another output for the video
// (DVOutputChoiceChanged()). Where its HDR10+ wins, the stream says so (doviHdr10PlusWins), the player opens
// it again as for a new file (CVideoPlayer::CheckStreamChanges()), and it plays as the HDR10+ it also is:
// its base layer, the HDR10 picture, with its HDR10+ metadata (no native output, no reconstruction). Where
// its Dolby Vision wins (the default), nothing changes: it is only looked at.
void CDVDDemuxFFmpeg::ProbeDualHdr10Plus(CDemuxStream* stream,
                                         int streamIdx,
                                         const uint8_t* data,
                                         int size)
{
  static constexpr unsigned int PROBED_PACKETS = 48;
  // (Hades: HEVC and AV1, whose profile 10.1 is chosen between as 8.1 is: DVBRIDGE::DualVerdictOf())
  if (!stream || stream->type != StreamType::VIDEO || !CDVHdr10Plus::Reads(stream->codec) ||
      streamIdx == m_dvEnhancementIndex || !data || size <= 0)
    return;
  auto* video = static_cast<CDemuxStreamVideo*>(stream);
  if (video->doviHdr10Plus || !video->dovi.dv_profile || video->doviMeasured ||
      video->doviFromHdr10Plus || m_dvMeasured.count(streamIdx))
    return;
  unsigned int& probed = m_dvDualProbed[streamIdx];
  if (probed >= PROBED_PACKETS)
    return;
  ++probed;
  const AVStream* avStream = m_pFormatContext->streams[streamIdx];
  const CDVHdr10Plus::AccessUnit unit =
      CDVHdr10Plus::Read(avStream->codecpar->codec_id, data, static_cast<size_t>(size),
                         CDVLayerMerge::LengthSize(avStream->codecpar));
  if (unit.t35.empty())
  {
    if (probed == PROBED_PACKETS)
      CLog::Log(LOGDEBUG, "CDVDDemuxFFmpeg: stream {} is Dolby Vision with no HDR10+ metadata in its first {} "
                          "packets",
                streamIdx, PROBED_PACKETS);
    return;
  }
  video->doviHdr10Plus = true;
  CLog::Log(LOGINFO, "CDVDDemuxFFmpeg: stream {} is Dolby Vision with HDR10+ metadata of its own (packet {} "
                     "of those looked at)",
            streamIdx, probed);
  UpdateDualHdr10Plus(stream, streamIdx);
}

void CDVDDemuxFFmpeg::UpdateDualHdr10Plus(CDemuxStream* stream, int streamIdx)
{
  auto* video = static_cast<CDemuxStreamVideo*>(stream);
  const bool wins = DVBRIDGE::Hdr10PlusWins(DVBRIDGE::DualHdr10PlusFound(
      video->dovi.dv_profile, video->dovi.dv_bl_signal_compatibility_id));
  if (wins == video->doviHdr10PlusWins)
    return;
  video->doviHdr10PlusWins = wins;
  video->changes++;
  CLog::Log(LOGINFO, "CDVDDemuxFFmpeg: stream {} plays as {} from here on: it is opened again", streamIdx,
            wins ? "the HDR10+ it also is" : "Dolby Vision");
}

// Hades: a file that carries the picture twice, as a video stream with a Dolby Vision record of its own
// and one of HDR10 (or HDR10+) without Dolby Vision, plays the one that videoscreen.hadesdualhdr and the
// display choose (DVBRIDGE::TwoStreamsOf()), as a stream with both does; Kodi opened the first stream
// flagged default, or the first. Whether the HDR10 stream has HDR10+ metadata is known from its first
// packets, read ahead only where the choice depends on it (FindHdr10Plus()). Two tracks of one Dolby
// Vision picture (CDVLayerMerge) are one stream here, not two; a stream the user chose for the file
// stays (VideoPlayer).
void CDVDDemuxFFmpeg::ChooseHdrStream()
{
  m_preferredVideo = -1;
  int dolbyVision = -1;
  int hdr10 = -1;
  int profile = 0;
  for (const auto& [index, stream] : m_streams)
  {
    if (!stream || stream->type != StreamType::VIDEO)
      continue;
    const auto* video = static_cast<const CDemuxStreamVideo*>(stream);
    if (video->hdr_type == StreamHdrType::HDR_TYPE_DOLBYVISION && video->dovi.dv_profile != 0)
    {
      if (dolbyVision < 0)
      {
        dolbyVision = index;
        profile = video->dovi.dv_profile;
      }
    }
    else if ((video->hdr_type == StreamHdrType::HDR_TYPE_HDR10 ||
              video->hdr_type == StreamHdrType::HDR_TYPE_HDR10PLUS) &&
             video->dovi.dv_profile == 0 && hdr10 < 0)
      hdr10 = index;
  }
  if (dolbyVision < 0 || hdr10 < 0)
    return;
  int setting = 0;
  bool nativeDV = false;
  bool hdr10Plus = false;
  DVBRIDGE::TwoStreamsDisplay(setting, nativeDV, hdr10Plus);
  bool seen = false;
  std::string looked = "not needed for the choice";
  if (DVBRIDGE::TwoStreamsNeedHdr10Plus(setting, nativeDV, hdr10Plus))
    looked = FindHdr10Plus(hdr10, seen);
  const DVBRIDGE::TwoStreams verdict = DVBRIDGE::TwoStreamsOf(setting, nativeDV, hdr10Plus, seen);
  m_preferredVideo = DVBRIDGE::TwoStreamsPick(verdict, m_streams[dolbyVision]->uniqueId,
                                              m_streams[hdr10]->uniqueId);
  CLog::Log(LOGINFO,
            "CDVDDemuxFFmpeg: the picture twice, Dolby Vision (stream {}, profile {}) and HDR10 "
            "(stream {}; HDR10+ metadata in its first packets: {}); the display takes native Dolby "
            "Vision: {}, HDR10+: {}; \"Videos with both Dolby Vision and HDR10+\" "
            "(videoscreen.hadesdualhdr): {}: {}",
            dolbyVision, profile, hdr10, looked, nativeDV ? "yes" : "no", hdr10Plus ? "yes" : "no",
            setting == static_cast<int>(DVBRIDGE::DualHdr::HDR10PLUS) ? "HDR10+" : "Dolby Vision",
            DVBRIDGE::TwoStreamsText(verdict));
}

// Hades: only a file read from its start by a plain input, as PrefetchForSoftTelecine(): a disc has
// its navigation run inside the reading, and a stream that is live must not be read ahead; the
// packets go to the player after, as if they had not been read (ReadFrame())
std::string CDVDDemuxFFmpeg::FindHdr10Plus(int index, bool& seen)
{
  static constexpr unsigned int MAX_UNITS = 24;
  static constexpr size_t MAX_PACKETS = 600;
  static constexpr size_t MAX_BYTES = 32 * 1024 * 1024;
  static constexpr auto MAX_TIME = std::chrono::milliseconds(1500);

  seen = false;
  if (!m_pFormatContext || !m_pInput || !m_pInput->IsStreamType(DVDSTREAM_TYPE_FILE) ||
      m_pInput->IsRealtime() || m_checkTransportStream || !m_prefetched.empty() ||
      m_dvBaseIndex >= 0 || index < 0 ||
      static_cast<unsigned int>(index) >= m_pFormatContext->nb_streams)
    return "not known (not read ahead: not a file read from its start by a plain input)";
  const AVCodecParameters* par = m_pFormatContext->streams[index]->codecpar;
  if (!CDVHdr10Plus::Reads(par->codec_id))
    return "not known (neither HEVC nor AV1)";
  const int lengthSize = CDVLayerMerge::LengthSize(par);
  unsigned int units = 0;
  size_t bytes = 0;
  const auto begin = std::chrono::steady_clock::now();
  m_timeout.Set(2s);
  while (!seen && units < MAX_UNITS && m_prefetched.size() < MAX_PACKETS && bytes < MAX_BYTES &&
         std::chrono::steady_clock::now() - begin < MAX_TIME)
  {
    AVPacket* packet = av_packet_alloc();
    if (!packet)
      break;
    if (av_read_frame(m_pFormatContext, packet) < 0)
    {
      av_packet_free(&packet);
      break;
    }
    bytes += static_cast<size_t>(std::max(packet->size, 0));
    m_prefetched.push_back(packet);
    if (packet->stream_index != index || packet->size <= 0)
      continue;
    ++units;
    seen = !CDVHdr10Plus::Read(par->codec_id, packet->data, static_cast<size_t>(packet->size),
                               lengthSize)
                .t35.empty();
  }
  m_timeout.SetInfinite();
  return seen ? StringUtils::Format("yes, in its access unit {}", units)
              : StringUtils::Format("none in its first {} access units ({} packets, {} KiB read "
                                    "ahead)",
                                    units, m_prefetched.size(), bytes / 1024);
}

// Hades: a HEVC or AV1 stream that no Dolby Vision record declares, whose packets bring no RPU, and whose HDR10+
// metadata are to be sent as Dolby Vision (DVBRIDGE::Hdr10PlusAsDolbyVision(),
// videoscreen.hadesdvfromhdr10plusmode): the first access unit that can make it so (CDVHdr10Plus) makes it Dolby
// Vision of profile 8.1 from here on, and the decoder makes the metadata of each of its pictures from that
// picture's own HDR10+ metadata. Anything else stays as it is.
void CDVDDemuxFFmpeg::ProbeHdr10Plus(CDemuxStream* stream,
                                     int streamIdx,
                                     const uint8_t* data,
                                     int size,
                                     unsigned int& probed,
                                     unsigned int done)
{
  const AVStream* avStream = m_pFormatContext->streams[streamIdx];
  const CDVHdr10Plus::AccessUnit unit =
      CDVHdr10Plus::Read(avStream->codecpar->codec_id, data, static_cast<size_t>(size),
                         CDVLayerMerge::LengthSize(avStream->codecpar));
  auto* video = static_cast<CDemuxStreamVideo*>(stream);
  const bool containerMastering =
      video->masteringMetaData && video->masteringMetaData->has_luminance;
  // Hades: an HLG stream (BT.2020, ARIB STD-B67): no HDR10 or HDR10+ in it; it is sent as Dolby
  // Vision
  // where the setting says so (ProbeHlg())
  if (m_dvMeasuredHlg.count(streamIdx) ||
      CDVHdr10Plus::Hlg(avStream->codecpar, unit.alternativeTransfer))
  {
    // Hades: an HLG stream that "HLG as Dolby Vision" would send as Dolby Vision but whose coding
    // the conversion is not written for stays HLG: kodi.log says why, once a stream
    if (!m_dvMeasuredHlg.count(streamIdx) && !m_hlgIneligibleTold.count(streamIdx))
    {
      if (const char* why = CDVHdr10Plus::HlgIneligibility(avStream->codecpar))
      {
        m_hlgIneligibleTold[streamIdx] = true;
        if (DVBRIDGE::HlgAsDolbyVision())
          CLog::Log(LOGINFO,
                    "CDVDDemuxFFmpeg: stream {} is HLG and stays HLG, not sent as Dolby Vision "
                    "(videoscreen.hadeshlgasdv): {}; HLG is sent as Dolby Vision from 10-bit "
                    "4:2:0 in the BT.2020 matrix for non-constant luminance, limited range and "
                    "progressive only",
                    streamIdx, why);
      }
    }
    ProbeHlg(stream, streamIdx, CDVHdr10Plus::HlgMeasurable(unit, avStream->codecpar),
             unit.dolbyVision);
    return;
  }
  // Hades: HDR10 measured as Dolby Vision: the first access unit that can be measured makes it so;
  // the stream goes on being looked at, and its HDR10+ metadata or Dolby Vision give it back
  if (m_dvMeasured.count(streamIdx))
  {
    if (!unit.t35.empty() || unit.dolbyVision)
      UnmakeMeasured(stream, streamIdx,
                     unit.dolbyVision ? "it has units of Dolby Vision" : "it has HDR10+ metadata");
    else
      return;
  }
  else if (unit.t35.empty())
  {
    if (!CDVHdr10Plus::Measurable(unit, avStream->codecpar, containerMastering) ||
        !DVBRIDGE::Hdr10AsDolbyVision())
      return;
    AVDOVIDecoderConfigurationRecord record{};
    const AVRational rate =
        av_guess_frame_rate(m_pFormatContext, const_cast<AVStream*>(avStream), nullptr);
    if (!CDVHdr10Plus::Record(avStream->codecpar, rate, record))
      return;
    CLog::Log(LOGINFO,
              "CDVDDemuxFFmpeg: stream {} is HDR10: it is Dolby Vision profile 8.1 from here on, with "
              "metadata that Hades measures from the picture (HDR10 as Dolby Vision)",
              streamIdx);
    m_dvPromoted[streamIdx] = record;
    m_dvMeasured[streamIdx] = true;
    video->doviMeasured = true;
    PromoteDolbyVision(stream, record, nullptr);
    return;
  }
  if (unit.t35.empty())
    return;
  const CDVHdr10Plus::Verdict verdict =
      CDVHdr10Plus::Judge(unit, avStream->codecpar, containerMastering);
  bool withoutStatistics = false;
  if (verdict != CDVHdr10Plus::Verdict::HDR10PLUS)
  {
    if (CDVHdr10Plus::WithoutStatistics(unit, avStream->codecpar, containerMastering))
      ++m_dvWithoutStatistics[streamIdx];
    // Hades: HDR10+ metadata that bring no statistics in any access unit looked at (they never did
    // in this stream so far): sent as Dolby Vision all the same, measured from the picture where
    // they give no level 1 block (CDVHdr10PlusFill), where that is on (<video><dvhdr10plusfill>)
    // and the measurement is not known to be unavailable (DVBRIDGE::Hdr10PlusFillFor())
    const auto component = CServiceBroker::GetSettingsComponent();
    const bool fill = DVBRIDGE::Hdr10PlusFillFor(
        !component || component->GetAdvancedSettings()->m_videoDVHdr10PlusFill,
        DVBRIDGE::MeasurementUnavailable());
    withoutStatistics = verdict == CDVHdr10Plus::Verdict::NOT_YET && probed >= done && fill &&
                        m_dvWithoutStatistics[streamIdx] > 0;
    // (the last access unit looked at, or one that says that it never will be: said once)
    if (!withoutStatistics && (verdict != CDVHdr10Plus::Verdict::NOT_YET || probed >= done))
    {
      probed = done;
      CLog::Log(LOGDEBUG, "CDVDDemuxFFmpeg: stream {} has HDR10+ metadata; not as Dolby Vision: {}",
                streamIdx, CDVHdr10Plus::Why(unit, avStream->codecpar, containerMastering));
    }
    if (!withoutStatistics)
      return;
  }
  probed = done;
  // (Hades: for the choice of the output of the video, which differs for HDR10+)
  DVBRIDGE::Hdr10PlusFound();
  if (!DVBRIDGE::Hdr10PlusAsDolbyVision())
  {
    // (Hades: why, said once a video at the info level by Hdr10PlusAsDolbyVision())
    CLog::Log(LOGDEBUG,
              "CDVDDemuxFFmpeg: stream {} has HDR10+ metadata; not sent as Dolby Vision ({})",
              streamIdx, DVBRIDGE::Hdr10PlusAsDolbyVisionWhyNow());
    return;
  }
  AVDOVIDecoderConfigurationRecord record{};
  const AVRational rate =
      av_guess_frame_rate(m_pFormatContext, const_cast<AVStream*>(avStream), nullptr);
  if (!CDVHdr10Plus::Record(avStream->codecpar, rate, record))
    return;
  if (withoutStatistics)
    CLog::Log(LOGINFO,
              "CDVDDemuxFFmpeg: stream {} is HDR10+ without Dolby Vision, and its HDR10+ metadata give "
              "no statistics in the {} access units of them looked at: it is Dolby Vision profile 8.1 "
              "from here on, with metadata measured from the picture where its HDR10+ give none "
              "(HDR10+ as Dolby Vision)",
              streamIdx, m_dvWithoutStatistics[streamIdx]);
  else
    CLog::Log(LOGINFO,
              "CDVDDemuxFFmpeg: stream {} is HDR10+ without Dolby Vision: it is Dolby Vision profile "
              "8.1 from here on, with metadata made from its HDR10+ metadata (HDR10+ as Dolby Vision)",
              streamIdx);
  m_dvPromoted[streamIdx] = record;
  m_dvFromHdr10Plus[streamIdx] = true;
  m_dvHdrBefore[streamIdx] = video->hdr_type;
  video->doviFromHdr10Plus = true;
  PromoteDolbyVision(stream, record, nullptr);
}

// Hades: an HLG stream that no Dolby Vision declares, whose packets bring no RPU, sent as Dolby
// Vision
// where the setting says (DVBRIDGE::HlgAsDolbyVision(), videoscreen.hadeshlgasdv: off by default):
// the
// first access unit that can be measured (CDVHdr10Plus::HlgMeasurable()) makes it Dolby Vision of
// profile
// 8.1 from here on, its picture converted to PQ by the bridge and its metadata measured from that
// picture. Anything else, and every doubt, leaves it HLG as it is: the stream is looked at over the
// packets that follow, and units of Dolby Vision give it back.
void CDVDDemuxFFmpeg::ProbeHlg(CDemuxStream* stream,
                               int streamIdx,
                               bool measurable,
                               bool dolbyVision)
{
  const AVStream* avStream = m_pFormatContext->streams[streamIdx];
  auto* video = static_cast<CDemuxStreamVideo*>(stream);
  if (m_dvMeasuredHlg.count(streamIdx))
  {
    if (dolbyVision)
      UnmakeMeasured(stream, streamIdx, "it has units of Dolby Vision");
    return;
  }
  if (!measurable || !DVBRIDGE::HlgAsDolbyVision())
    return;
  AVDOVIDecoderConfigurationRecord record{};
  const AVRational rate =
      av_guess_frame_rate(m_pFormatContext, const_cast<AVStream*>(avStream), nullptr);
  if (!CDVHdr10Plus::HlgRecord(avStream->codecpar, rate, record))
    return;
  const AVPixFmtDescriptor* desc =
      av_pix_fmt_desc_get(static_cast<AVPixelFormat>(avStream->codecpar->format));
  const bool eightBits = desc && desc->comp[0].depth == 8;
  CLog::Log(
      LOGINFO,
      "CDVDDemuxFFmpeg: stream {} is HLG (BT.2020, {} bits, limited range; as its decoder takes "
      "it, also where only an SEI says HLG): it is Dolby Vision profile 8.1 from here on (HLG "
      "as Dolby Vision, videoscreen.hadeshlgasdv, and the display takes Dolby Vision): its "
      "picture is converted to PQ as the reference display of "
      "BT.2100 shows HLG (1000 cd/m2, system gamma 1.2) and its metadata are measured from that "
      "picture{}. This changes the picture on purpose",
      streamIdx, eightBits ? 8 : 10,
      eightBits ? " (its 8-bit picture given to the conversion as the same picture in 10 bits, "
                  "each code v as v << 2)"
                : "");
  m_dvPromoted[streamIdx] = record;
  m_dvMeasured[streamIdx] = true;
  m_dvMeasuredHlg[streamIdx] = true;
  video->doviMeasured = true;
  video->doviFromHlg = true;
  PromoteDolbyVision(stream, record, nullptr);
}

// Hades: a stream made Dolby Vision measured from the picture that turns out to have HDR10+ metadata
// or Dolby Vision of its own: given back as it was (VideoPlayer opens its codec again), so that its
// own metadata are never replaced by measured ones
void CDVDDemuxFFmpeg::UnmakeMeasured(CDemuxStream* stream, int streamIdx, const char* why)
{
  const bool hlg = m_dvMeasuredHlg.erase(streamIdx) != 0;
  m_dvMeasured.erase(streamIdx);
  m_dvPromoted.erase(streamIdx);
  auto* video = dynamic_cast<CDemuxStreamVideo*>(stream);
  if (!video)
    return;
  video->doviFromHlg = false;
  CLog::Log(LOGINFO,
            "CDVDDemuxFFmpeg: stream {} is not measured as Dolby Vision after all: {}; it plays as "
            "it is",
            streamIdx, why);
  video->doviMeasured = false;
  video->dovi = {};
  // (an HLG stream goes back to HLG: never to HDR10)
  video->hdr_type = hlg ? StreamHdrType::HDR_TYPE_HLG : StreamHdrType::HDR_TYPE_HDR10;
  video->changes++;
}

void CDVDDemuxFFmpeg::UnmakeFromHdr10Plus(CDemuxStream* stream, int streamIdx, const char* why)
{
  m_dvFromHdr10Plus.erase(streamIdx);
  m_dvPromoted.erase(streamIdx);
  const auto before = m_dvHdrBefore.find(streamIdx);
  const StreamHdrType type =
      before != m_dvHdrBefore.end() ? before->second : StreamHdrType::HDR_TYPE_HDR10;
  m_dvHdrBefore.erase(streamIdx);
  auto* video = dynamic_cast<CDemuxStreamVideo*>(stream);
  if (!video)
    return;
  CLog::Log(LOGINFO,
            "CDVDDemuxFFmpeg: stream {} is not made Dolby Vision from its HDR10+ metadata any "
            "more: {}; it plays as it is",
            streamIdx, why);
  video->doviFromHdr10Plus = false;
  video->dovi = {};
  video->hdr_type = type;
  video->changes++;
}

// Hades: the user chose another output for the video that plays (the video settings of the player,
// DVBRIDGE::OutputChoice). Only the streams that this demuxer makes Dolby Vision are concerned: one
// made so is given back where the choice now says no; one that it looked at and left as it was is
// looked at again where it may now say yes (the packets after the seek that VideoPlayer makes).
// A stream's own Dolby Vision is never touched.
void CDVDDemuxFFmpeg::DVOutputChoiceChanged()
{
  if (!m_pFormatContext)
    return;
  const bool measured = DVBRIDGE::Hdr10AsDolbyVision();
  const bool fromHdr10Plus = DVBRIDGE::Hdr10PlusAsDolbyVision();
  const bool fromHlg = DVBRIDGE::HlgAsDolbyVision();
  for (unsigned int i = 0; i < m_pFormatContext->nb_streams; ++i)
  {
    const int streamIdx = static_cast<int>(i);
    CDemuxStream* stream = GetStream(streamIdx);
    if (!stream || stream->type != StreamType::VIDEO)
      continue;
    auto* video = static_cast<CDemuxStreamVideo*>(stream);
    // Hades: Dolby Vision with HDR10+ of its own: which of them it is sent with (ProbeDualHdr10Plus())
    if (video->doviHdr10Plus)
    {
      UpdateDualHdr10Plus(stream, streamIdx);
      continue;
    }
    if (m_dvMeasured.count(streamIdx))
    {
      // (Hades: an HLG stream is sent as Dolby Vision for HLG as Dolby Vision, not for HDR10
      // measured)
      if (!(m_dvMeasuredHlg.count(streamIdx) ? fromHlg : measured))
      {
        UnmakeMeasured(stream, streamIdx, "the user chose another output for this video");
        // (looked at no more: the choice says no, and its own HDR10+ or Dolby Vision would have
        // given it back already)
        m_dvProbed[streamIdx] = std::numeric_limits<unsigned int>::max();
      }
      continue;
    }
    if (m_dvFromHdr10Plus.count(streamIdx))
    {
      if (!fromHdr10Plus)
      {
        UnmakeFromHdr10Plus(stream, streamIdx, "the user chose another output for this video");
        m_dvProbed[streamIdx] = std::numeric_limits<unsigned int>::max();
      }
      continue;
    }
    // its own Dolby Vision (from the container or its RPUs), or of a codec whose access units are
    // not read (neither HEVC nor AV1, CDVHdr10Plus::Reads()): not this demuxer's to make
    if (video->hdr_type == StreamHdrType::HDR_TYPE_DOLBYVISION || video->dovi.dv_profile ||
        !CDVHdr10Plus::Reads(stream->codec) || streamIdx == m_dvBaseIndex ||
        streamIdx == m_dvEnhancementIndex)
      continue;
    if (measured || fromHdr10Plus || fromHlg)
    {
      m_dvProbed[streamIdx] = 0;
      CLog::Log(LOGINFO,
                "CDVDDemuxFFmpeg: stream {} is looked at again for the output chosen for this video",
                streamIdx);
    }
  }
}

void CDVDDemuxFFmpeg::ReportDVLayers()
{
  const CDVLayerMerge::Counts& counts = m_dvMerge.GetCounts();
  if (counts.joined + counts.alone == m_dvReported)
    return;

  m_dvReported = counts.joined + counts.alone;
  // (Hades: the offset of the decoding times of the two tracks, where one was learned or tried)
  std::string offset;
  if ((counts.offsets || counts.unconfirmed) && m_pFormatContext && m_dvBaseIndex >= 0 &&
      static_cast<unsigned int>(m_dvBaseIndex) < m_pFormatContext->nb_streams)
    offset = StringUtils::Format(
        "; the decoding times of the enhancement track are paired {:.3f} ms off those of the base "
        "track ({} offsets learned; {} random-access pictures of both layers at the same time "
        "were followed by pictures in another order, and taught nothing)",
        counts.offset * av_q2d(m_pFormatContext->streams[m_dvBaseIndex]->time_base) * 1000,
        counts.offsets, counts.unconfirmed);
  CLog::Log(LOGINFO,
            "CDVDDemuxFFmpeg: Dolby Vision in two tracks so far{}: {} access units joined and {} "
            "without their enhancement layer; {} enhancement packets had no base packet ({} of "
            "them before the first access unit joined after the start or a seek) and {} were not "
            "unit streams; at most {} base and {} enhancement packets waited for the other layer; "
            "the time of {} enhancement access units could not be used (they are presented "
            "before the start time of the file){}",
            m_dvMerge.RpuOnly() ? " (the RPUs of the second track alone, profile 8.1)" : "",
            counts.joined, counts.alone, counts.dropped, counts.droppedFirst, counts.malformed,
            counts.waited, counts.queued, counts.unusable, offset);
}

void CDVDDemuxFFmpeg::TellDVOffset()
{
  const CDVLayerMerge::Counts& counts = m_dvMerge.GetCounts();
  m_dvOffsetsTold = counts.offsets;
  if (m_dvOffsetLines >= 4 || (counts.offset == 0 && m_dvOffsetLines == 0) ||
      m_dvBaseIndex < 0 || static_cast<unsigned int>(m_dvBaseIndex) >= m_pFormatContext->nb_streams)
    return;
  ++m_dvOffsetLines;
  const double ms =
      counts.offset * av_q2d(m_pFormatContext->streams[m_dvBaseIndex]->time_base) * 1000;
  CLog::Log(LOGINFO,
            "CDVDDemuxFFmpeg: Dolby Vision in two tracks: the decoding times of the enhancement "
            "track (stream {}) are {:.3f} ms {} those of the base track (stream {}), with the "
            "same pictures in the same order (a random-access picture of both layers presented "
            "at the same time, and the {} access units after it): its packets pair by their "
            "decoding time less that{}",
            m_dvEnhancementIndex, ms < 0 ? -ms : ms, ms < 0 ? "before" : "after", m_dvBaseIndex,
            CDVLayerMerge::CONFIRM, m_dvOffsetLines == 4 ? " (not told again for this pair)" : "");
}
#endif

// Hades: the player's navigator knows, when a title starts, whether it was read as soft telecined
// film
// (CDiscSoftTelecineScan). Told here, at the first picture of the title, before the player has
// opened its video: the stream says 23.976, not interlaced, and the mode is chosen for it once.
void CDVDDemuxFFmpeg::ApplyDiscSoftTelecine(CDemuxStream* stream)
{
  auto* video = dynamic_cast<CDemuxStreamVideo*>(stream);
  if (!video || !m_pInput || !m_pInput->IsStreamType(DVDSTREAM_TYPE_DVD))
    return;
  const auto navigator = std::dynamic_pointer_cast<CDVDInputStreamNavigator>(m_pInput);
  if (!navigator)
    return;
  using KODI::FIELDCADENCE::Cadence;
  unsigned int generation = 0;
  KODI::DISC::FilmFields fields;
  int film = navigator->GetSoftTelecine(generation, std::chrono::milliseconds(0), &fields);
  if (generation == m_discSoftTelecineGeneration)
    return;
  if (film < 0)
  {
    // not read yet: wait a little, once for this title (the reading goes on in the background)
    film = navigator->GetSoftTelecine(generation, std::chrono::milliseconds(1500), &fields);
  }
  m_discSoftTelecineGeneration = generation;
  const bool wanted = film == 1;
  // (Hades: a film in the fields of interlaced video, CDiscSoftTelecineScan; a soft telecine wins)
  Cadence cadence = fields.cadence;
  if (wanted || !FilmCadenceWanted())
    cadence = Cadence::UNKNOWN;
  if (wanted == video->softTelecine && cadence == video->filmCadence)
    return;
  if (m_discStream.saved)
  {
    video->iFpsRate = m_discStream.fpsRate;
    video->iFpsScale = m_discStream.fpsScale;
    video->interlaced = m_discStream.interlaced;
  }
  video->softTelecine = false;
  video->filmCadence = Cadence::UNKNOWN;
  if (wanted)
  {
    m_discStream = {true, video->iFpsRate, video->iFpsScale, video->interlaced};
    video->iFpsRate = 24000;
    video->iFpsScale = 1001;
    video->interlaced = false;
    video->softTelecine = true;
    CLog::Log(
        LOGINFO,
        "CDVDDemuxFFmpeg: this DVD title is MPEG-2 video with soft telecine (the pictures of a "
        "film at 23.976 that carry the flags to be shown at 29.97, as read before it started): "
        "each is shown once, at the pace of the film");
  }
  else if (cadence != Cadence::UNKNOWN)
  {
    m_discStream = {true, video->iFpsRate, video->iFpsScale, video->interlaced};
    if (ApplyFilmCadence(*video, cadence, fields.codedRate, fields.codedScale))
      CLog::Log(LOGINFO,
                "CDVDDemuxFFmpeg: this DVD title is a {} (as places of it decoded before it "
                "started showed): its pictures are put back together and shown at {:.3f}",
                KODI::FIELDCADENCE::NameOf(cadence),
                static_cast<double>(video->iFpsRate) / video->iFpsScale);
    else
      m_discStream.saved = false;
  }
  else
    CLog::Log(LOGDEBUG, "CDVDDemuxFFmpeg: this title is shown as the stream says");
  ++video->changes;
}

// Hades: whether films in the fields of interlaced video are put back together
// (videoplayer.hadesfilmfields, on by default)
bool CDVDDemuxFFmpeg::FilmCadenceWanted()
{
  const auto settings = CServiceBroker::GetSettingsComponent();
  return settings && settings->GetSettings() &&
         settings->GetSettings()->GetBool(CSettings::SETTING_VIDEOPLAYER_HADESFILMFIELDS);
}

// Hades: what a stream that is a film in its fields says of itself: the rate of the film, not
// interlaced; false (and nothing changed) where the rate of its coded frames is not one the
// cadence is of
bool CDVDDemuxFFmpeg::ApplyFilmCadence(CDemuxStreamVideo& video,
                                       KODI::FIELDCADENCE::Cadence cadence,
                                       int codedRate,
                                       int codedScale)
{
  int rate = 0;
  int scale = 0;
  if (!KODI::FIELDCADENCE::FilmRateOf(cadence, codedRate, codedScale, rate, scale))
    return false;
  video.iFpsRate = rate;
  video.iFpsScale = scale;
  video.codedFpsRate = codedRate;
  video.codedFpsScale = codedScale;
  video.interlaced = false;
  video.filmCadence = cadence;
  return true;
}

void CDVDDemuxFFmpeg::ClearPrefetched()
{
  for (AVPacket* packet : m_prefetched)
    av_packet_free(&packet);
  m_prefetched.clear();
}

namespace
{
const char* VerdictName(KODI::MPEG2::CSoftTelecineDetector::Verdict verdict)
{
  return verdict == KODI::MPEG2::CSoftTelecineDetector::Verdict::FILM       ? "film"
         : verdict == KODI::MPEG2::CSoftTelecineDetector::Verdict::NOT_FILM ? "not film"
                                                                            : "not told";
}

// Hades: points of the file further on (KODI::MPEG2::SampleFile()), read with a handle of their own
// (the input of libavformat is left where it is), headers only, no decoding; not over the internet,
// where each point costs a request of its own: there the start of the file decides
KODI::MPEG2::CSoftTelecineDetector::Verdict SampleForSoftTelecine(
    const std::string& path,
    bool programStream,
    KODI::MPEG2::CSoftTelecineDetector::Verdict start,
    int frameRateCode,
    int& filmRateCode,
    std::string& said,
    const std::function<bool()>& aborted)
{
  using namespace KODI::MPEG2;
  static constexpr auto MAX_TIME = std::chrono::milliseconds(1500);
  if (URIUtils::IsInternetStream(path))
    return start;
  XFILE::CFile file;
  if (!file.Open(path, XFILE::READ_TRUNCATED | XFILE::READ_NO_CACHE))
    return start;
  const int64_t length = file.GetLength();
  const auto begin = std::chrono::steady_clock::now();
  const FileSamples samples = SampleFile(
      length, programStream, frameRateCode, start,
      [&file](int64_t offset, size_t size, std::vector<uint8_t>& out)
      {
        if (file.Seek(offset, SEEK_SET) != offset)
          return false;
        const size_t before = out.size();
        out.resize(before + size);
        size_t got = 0;
        while (got < size)
        {
          const ssize_t r = file.Read(out.data() + before + got, size - got);
          if (r <= 0)
            break;
          got += static_cast<size_t>(r);
        }
        out.resize(before + got);
        return got > 0;
      },
      [begin, &aborted]
      { return std::chrono::steady_clock::now() - begin > MAX_TIME || aborted(); });
  file.Close();
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - begin)
                      .count();
  const CSoftTelecineDetector::Verdict verdict = MajorityOf(start, samples.verdicts);
  if (verdict == CSoftTelecineDetector::Verdict::FILM && samples.filmFrameRateCode &&
      start != CSoftTelecineDetector::Verdict::FILM)
    filmRateCode = samples.filmFrameRateCode;
  for (size_t i = 0; i < samples.verdicts.size(); ++i)
    said += StringUtils::Format("; at {:.0f} %: {}", SAMPLE_POINTS[i] * 100.0,
                                VerdictName(samples.verdicts[i]));
  said += StringUtils::Format(" ({} KiB read in {} ms)", samples.bytes / 1024, ms);
  return verdict;
}

// Hades: the points of a file further on (KODI::MPEG2::SAMPLE_POINTS: 50, 10 and 75 % of its
// length), each decoded for the cadence of its fields (KODI::FIELDCADENCE::CProbe): 2 MiB of the
// file at each, read with a handle of their own, its video taken out of the packets of a program
// or transport stream or the blocks of a Matroska file, or the bytes as they are for an
// elementary stream. All three are read: a film is only told where they agree
// (KODI::FIELDCADENCE::Decide()). Not over the internet; 1.5 s at the most, a point not read
// tells nothing.
std::vector<KODI::FIELDCADENCE::Cadence> SampleForFieldCadence(
    const std::string& path,
    const std::string& format,
    std::string& said,
    const std::function<bool()>& aborted)
{
  using namespace KODI::FIELDCADENCE;
  static constexpr auto MAX_TIME = std::chrono::milliseconds(1500);
  static constexpr size_t POINT_BYTES = 2 * 1024 * 1024;
  std::vector<Cadence> points;
  if (URIUtils::IsInternetStream(path))
    return points;
  XFILE::CFile file;
  if (!file.Open(path, XFILE::READ_TRUNCATED | XFILE::READ_NO_CACHE))
    return points;
  const int64_t length = file.GetLength();
  const auto begin = std::chrono::steady_clock::now();
  size_t bytes = 0;
  for (const double point : KODI::MPEG2::SAMPLE_POINTS)
  {
    Cadence verdict = Cadence::UNKNOWN;
    const int64_t offset = static_cast<int64_t>(static_cast<double>(length) * point);
    std::vector<uint8_t> raw(POINT_BYTES);
    size_t got = 0;
    if (length > 0 && file.Seek(offset, SEEK_SET) == offset)
    {
      while (got < raw.size() && std::chrono::steady_clock::now() - begin < MAX_TIME &&
             !aborted())
      {
        const ssize_t r = file.Read(raw.data() + got, std::min<size_t>(256 * 1024, raw.size() - got));
        if (r <= 0)
          break;
        got += static_cast<size_t>(r);
      }
    }
    raw.resize(got);
    bytes += got;
    if (!raw.empty() && std::chrono::steady_clock::now() - begin < MAX_TIME && !aborted())
    {
      CProbe probe;
      if (format == "mpeg")
        probe.AddStretch(KODI::MPEG2::ProgramStreamVideo(raw.data(), raw.size()));
      else if (format == "mpegts")
        probe.AddStretch(TransportStreamVideo(raw.data(), raw.size()));
      else if (format.starts_with("matroska"))
        probe.AddStretch(MatroskaVideo(raw.data(), raw.size()));
      else
        probe.AddStretch(raw);
      verdict = probe.Finish();
      said += StringUtils::Format("; at {:.0f} %: {} ({} pictures)", point * 100.0, NameOf(verdict),
                                  probe.Pictures());
    }
    points.push_back(verdict);
  }
  file.Close();
  said += StringUtils::Format(" ({} KiB read and decoded in {} ms)", bytes / 1024,
                              std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::steady_clock::now() - begin)
                                  .count());
  return points;
}
} // namespace

// Hades: a film on a DVD or from one is MPEG-2 with soft telecine: pictures coded at 23.976 per
// second
// that carry the flags to be shown at 29.97 (repeat_first_field on every second one). Kodi showed
// each at 59.94 Hz with the 3:2 cadence. Whether a stream is such is in the flags of its first
// pictures, which are read here without decoding, before the streams are given to the player: it
// then picks 23.976 Hz once, for the whole file, and shows each picture once. Only a file that is
// read from its start by a plain input: a disc has its navigation run inside the reading, a stream
// that is live must not be read ahead, and what is not MPEG-2 video has no such flags.
void CDVDDemuxFFmpeg::PrefetchForSoftTelecine()
{
  using namespace KODI::MPEG2;
  static constexpr size_t MAX_PACKETS = 600;
  static constexpr size_t MAX_BYTES = 4 * 1024 * 1024;
  static constexpr auto MAX_TIME = std::chrono::milliseconds(1500);

  if (!m_pFormatContext || !m_pInput || !m_pInput->IsStreamType(DVDSTREAM_TYPE_FILE) ||
      m_pInput->IsRealtime() || m_checkTransportStream || !m_prefetched.empty())
    return;

  int index = -1;
  for (unsigned int i = 0; i < m_pFormatContext->nb_streams; ++i)
  {
    const AVStream* st = m_pFormatContext->streams[i];
    if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO &&
        st->codecpar->codec_id == AV_CODEC_ID_MPEG2VIDEO &&
        !(st->disposition & AV_DISPOSITION_ATTACHED_PIC))
    {
      index = static_cast<int>(i);
      break;
    }
  }
  auto* video = dynamic_cast<CDemuxStreamVideo*>(GetStream(index));
  if (index < 0 || !video)
    return;

  CSoftTelecineDetector detector;
  // (the rate that the container says, for pictures before the first sequence header of the stream)
  const AVRational containerRate = m_pFormatContext->streams[index]->codecpar->framerate;
  detector.SetFrameRateCode(containerRate.num == 30000 && containerRate.den == 1001 ? 4
                            : containerRate.num == 30 && containerRate.den == 1     ? 5
                                                                                    : 0);
  bool progressiveSequence = false;
  std::vector<PictureFlags> pictures;
  size_t bytes = 0;
  // Hades: and a film in the fields of interlaced video (FieldCadence.h): the first pictures are
  // decoded too, for a stream whose frames are at 25, 29.97 or 30 (frame_rate_code 3 to 5)
  const bool wantFields = FilmCadenceWanted();
  const auto fieldRate = [&detector]
  {
    const int code = detector.FrameRateCode();
    return code == 0 || (code >= 3 && code <= 5);
  };
  // (its decoder only where the setting is on)
  std::unique_ptr<KODI::FIELDCADENCE::CProbe> fields;
  if (wantFields)
    fields = std::make_unique<KODI::FIELDCADENCE::CProbe>();
  const auto begin = std::chrono::steady_clock::now();
  m_timeout.Set(2s);
  while (m_prefetched.size() < MAX_PACKETS && bytes < MAX_BYTES &&
         std::chrono::steady_clock::now() - begin < MAX_TIME)
  {
    AVPacket* packet = av_packet_alloc();
    if (!packet)
      break;
    if (av_read_frame(m_pFormatContext, packet) < 0)
    {
      av_packet_free(&packet);
      break;
    }
    bytes += static_cast<size_t>(std::max(packet->size, 0));
    m_prefetched.push_back(packet);
    if (packet->stream_index != index)
      continue;
    pictures.clear();
    ParsePictures(packet->data, static_cast<size_t>(packet->size), progressiveSequence, pictures);
    CSoftTelecineDetector::Verdict verdict = detector.GetVerdict();
    for (const PictureFlags& picture : pictures)
      verdict = detector.Add(picture);
    const bool decoding = fields && fields->IsOpen() && fieldRate();
    if (decoding && !fields->Enough())
      fields->AddPacket(packet->data, static_cast<size_t>(std::max(packet->size, 0)));
    if (verdict != CSoftTelecineDetector::Verdict::UNKNOWN &&
        (verdict == CSoftTelecineDetector::Verdict::FILM || !decoding || fields->Enough()))
      break;
  }
  m_timeout.SetInfinite();
  // (only the groups of pictures that are complete: the last one is cut where the reading stopped)
  const CSoftTelecineDetector::Verdict start = detector.GetVerdict();
  int filmRateCode = detector.FilmFrameRateCode();

  // Hades: a file whose start is not what the rest of it is (a logo or an intro in video before
  // the film, a film that begins a video) is told by what most of it is: points further on are
  // read, for a sequence that can carry 2:3 pulldown (30000/1001 or 30, not progressive)
  CSoftTelecineDetector::Verdict verdict = start;
  int rate = 0;
  int scale = 0;
  std::string points;
  if (FilmRateOf(detector.FrameRateCode(), rate, scale) && !progressiveSequence)
    verdict = SampleForSoftTelecine(
        m_pInput->GetFileName(), strcmp(m_pFormatContext->iformat->name, "mpeg") == 0, start,
        detector.FrameRateCode(), filmRateCode, points,
        [this] { return m_abortRequested || (m_cancelCheck && m_cancelCheck()); });

  if (verdict == CSoftTelecineDetector::Verdict::FILM && FilmRateOf(filmRateCode, rate, scale))
  {
    video->iFpsRate = rate;
    video->iFpsScale = scale;
    video->interlaced = false;
    video->softTelecine = true;
    CLog::Log(LOGINFO,
              "CDVDDemuxFFmpeg: stream {} is MPEG-2 video with soft telecine (the pictures of a "
              "film at {:.3f} that carry the flags to be shown at {:.3f}; its first {} pictures: "
              "{}{}): each is shown once, at the pace of the film",
              index, static_cast<double>(rate) / scale, static_cast<double>(rate) * 1.25 / scale,
              detector.Count(), VerdictName(start), points);
  }
  else
  {
    CLog::Log(LOGDEBUG,
              "CDVDDemuxFFmpeg: stream {} is MPEG-2 video that does not show soft telecine (its "
              "first {} pictures: {}{}): shown as the stream says",
              index, detector.Count(), VerdictName(start), points);
    PrefetchForFieldCadence(*video, index, fields.get(), fieldRate());
  }
}

// Hades: a HEVC stream whose VUI has frame_field_info_present_flag is not known to be progressive
// from its parameter sets (PROGRESSIVE_VIDEO::Check()): FFmpeg's decoder marks a picture as
// interlaced where the pic_struct of its picture timing SEI says a field. Kodi then never gave it a
// mode at its own rate (25 Hz for 25p), and "Video at its own rate with VRR" never took it (the
// HDR10+ film on a Samsung Odyssey G60SD). The picture timing of its
// first access units is read here, without decoding, before the streams are given to the player,
// so that the first choice of a mode has it (no second change of mode): progressive where
// CPictureTimingProof says so. As PrefetchForSoftTelecine(), only a file read from its start by a
// plain input; the packets that the reads ahead before it took are looked at first, and those read
// here are added after them (ReadFrame() gives them all first, in order). Not where the two tracks
// of a Dolby Vision stream are joined (their packets go through CDVLayerMerge). Only where the
// verdict can change Kodi's choice of a mode (PictureTimingNotNeeded()): nothing is read, and no
// time taken, for a film at 23.976 with the VRR of videos off.
void CDVDDemuxFFmpeg::PrefetchForPictureTiming()
{
  using namespace PROGRESSIVE_VIDEO;

  if (!m_pFormatContext || !m_pInput || !m_pInput->IsStreamType(DVDSTREAM_TYPE_FILE) ||
      m_pInput->IsRealtime() || m_checkTransportStream)
    return;
#ifdef HAVE_DVBRIDGE
  if (m_dvBaseIndex >= 0)
    return;
#endif

  struct Probe
  {
    CDemuxStreamVideo* video = nullptr;
    int lengthSize = 0;
    CPictureTimingProof proof;
  };
  std::map<int, Probe> probes;
  // only where what it says can change a choice of a mode: no time is taken for a film at 23.976
  // with the VRR of videos off (PictureTimingNotNeeded())
  PictureTimingNeed need;
  if (const auto component = CServiceBroker::GetSettingsComponent(); component)
  {
    if (const auto settings = component->GetSettings(); settings)
    {
      need.settingsRead = true;
      need.adjustRefreshRate = settings->GetInt(CSettings::SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE) !=
                               ADJUST_REFRESHRATE_OFF;
      need.vrrVideo = settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESVRRVIDEOMODE) != 0;
      need.userWhitelist = !settings->GetList(CSettings::SETTING_VIDEOSCREEN_WHITELIST).empty();
      need.wholeMultiple = settings->GetBool(KODI::WINDOWING::WHOLE_MULTIPLE_SETTING);
    }
  }
  for (unsigned int i = 0; i < m_pFormatContext->nb_streams; ++i)
  {
    const AVStream* st = m_pFormatContext->streams[i];
    if (st->codecpar->codec_type != AVMEDIA_TYPE_VIDEO ||
        st->codecpar->codec_id != AV_CODEC_ID_HEVC ||
        (st->disposition & AV_DISPOSITION_ATTACHED_PIC))
      continue;
    auto* video = dynamic_cast<CDemuxStreamVideo*>(GetStream(static_cast<int>(i)));
    if (!video || video->interlaced || video->filmCadence != KODI::FIELDCADENCE::Cadence::UNKNOWN)
      continue;
    const Result scan = Check(AV_CODEC_ID_HEVC, st->codecpar->extradata,
                              static_cast<size_t>(std::max(st->codecpar->extradata_size, 0)));
    if (scan.progressive || !scan.byPictureTiming)
      continue;
    need.fps = video->iFpsRate > 0 && video->iFpsScale > 0
                   ? static_cast<double>(video->iFpsRate) / video->iFpsScale
                   : 0.0;
    if (const char* why = PictureTimingNotNeeded(need))
    {
      CLog::Log(
          LOGINFO,
          "CDVDDemuxFFmpeg: stream {} is HEVC whose VUI has frame_field_info_present_flag; its "
          "picture timing is not read ahead ({:.3f} fps): {}",
          i, need.fps, why);
      continue;
    }
    probes[static_cast<int>(i)] = {
        video,
        HevcLengthSize(st->codecpar->extradata,
                       static_cast<size_t>(std::max(st->codecpar->extradata_size, 0))),
        {}};
  }
  if (probes.empty())
    return;

  const auto allDone = [&probes]
  { return std::ranges::all_of(probes, [](const auto& p) { return p.second.proof.Done(); }); };
  const auto look = [&probes](const AVPacket* packet)
  {
    const auto it = probes.find(packet->stream_index);
    if (it == probes.end() || packet->size <= 0 || it->second.proof.Done())
      return;
    it->second.proof.Add(
        HevcPictureTiming(packet->data, static_cast<size_t>(packet->size), it->second.lengthSize));
  };
  // (what was read ahead already, then on from there)
  size_t bytes = 0;
  for (const AVPacket* packet : m_prefetched)
  {
    look(packet);
    bytes += static_cast<size_t>(std::max(packet->size, 0));
  }
  const auto begin = std::chrono::steady_clock::now();
  const auto elapsedMs = [&begin]
  {
    return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - begin)
                                    .count());
  };
  // (Hades: the limits of PictureTimingRead, which say why the read stopped where it did)
  const char* stoppedBy = nullptr;
  m_timeout.Set(2s);
  while (!allDone() &&
         !(stoppedBy = PictureTimingReadStops(m_prefetched.size(), bytes, elapsedMs())) &&
         !(m_abortRequested || (m_cancelCheck && m_cancelCheck())))
  {
    AVPacket* packet = av_packet_alloc();
    if (!packet)
      break;
    if (av_read_frame(m_pFormatContext, packet) < 0)
    {
      av_packet_free(&packet);
      break;
    }
    bytes += static_cast<size_t>(std::max(packet->size, 0));
    m_prefetched.push_back(packet);
    look(packet);
  }
  m_timeout.SetInfinite();
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - begin)
                      .count();

  for (auto& [index, probe] : probes)
  {
    const CPictureTimingProof& proof = probe.proof;
    switch (proof.Get())
    {
      case CPictureTimingProof::Verdict::PROGRESSIVE:
        probe.video->progressiveByTiming = true;
        CLog::Log(LOGINFO,
                  "CDVDDemuxFFmpeg: stream {} is HEVC whose VUI has frame_field_info_present_flag; "
                  "the picture timing of its first {} access units says whole progressive "
                  "pictures ({} of them timed; {} packets, {} KiB read ahead, {} ms): it is "
                  "progressive",
                  index, proof.Units(), proof.Timed(), m_prefetched.size(), bytes / 1024, ms);
        break;
      case CPictureTimingProof::Verdict::NOT_PROGRESSIVE:
        CLog::Log(LOGINFO,
                  "CDVDDemuxFFmpeg: stream {} is HEVC whose picture timing says pic_struct {} with "
                  "source_scan_type {} in its access unit {}: not taken as progressive, as before",
                  index, proof.PicStruct(), proof.SourceScanType(), proof.DeniedAt());
        break;
      case CPictureTimingProof::Verdict::UNKNOWN:
        CLog::Log(LOGINFO,
                  "CDVDDemuxFFmpeg: stream {} is HEVC whose VUI has frame_field_info_present_flag; "
                  "{} of its first {} access units had their picture timing (it takes {}; {} "
                  "packets, {} KiB read ahead, {} ms; stopped by {}): not known to be progressive, "
                  "as before",
                  index, proof.Timed(), proof.Units(), CPictureTimingProof::MIN_TIMED,
                  m_prefetched.size(), bytes / 1024, ms,
                  stoppedBy ? stoppedBy : "the end of the stream or a cancel");
        break;
    }
  }
}

// Hades: a film whose pictures are in the fields of interlaced video (3:2 pulldown, 2:2) or
// repeated in its frames (a film at 25 in 29.97): told from its start, decoded as it was read ahead
// (PrefetchForSoftTelecine()), and from points further on (SampleForFieldCadence()), before the
// streams are given to the player. Where they agree, the stream says the rate of the film, and the
// decoder puts each picture back together (CDVDVideoCodecFFmpeg::SetFilters()): the mode is chosen
// once, for the whole file, and is the film's.
void CDVDDemuxFFmpeg::PrefetchForFieldCadence(CDemuxStreamVideo& video,
                                              int index,
                                              KODI::FIELDCADENCE::CProbe* fields,
                                              bool rateOfFields)
{
  using namespace KODI::FIELDCADENCE;
  if (!fields || !rateOfFields || !fields->IsOpen())
    return;
  const Cadence start = fields->Finish();
  const Evidence evidence = fields->GetEvidence();
  int codedRate = 0;
  int codedScale = 0;
  if (!fields->CodedRate(codedRate, codedScale))
    return;
  std::string said;
  const std::vector<Cadence> points = SampleForFieldCadence(
      m_pInput->GetFileName(), m_pFormatContext->iformat->name, said,
      [this] { return m_abortRequested || (m_cancelCheck && m_cancelCheck()); });
  const Cadence cadence = Decide(start, points);
  if (cadence != Cadence::UNKNOWN && ApplyFilmCadence(video, cadence, codedRate, codedScale))
    CLog::Log(LOGINFO,
              "CDVDDemuxFFmpeg: stream {} is a {} at {:.3f} coded frames a second (its start: {} "
              "after {} pictures{}): its pictures are put back together and shown at {:.3f}",
              index, NameOf(cadence), static_cast<double>(codedRate) / codedScale, NameOf(start),
              fields->Pictures(), said, static_cast<double>(video.iFpsRate) / video.iFpsScale);
  else
    CLog::Log(LOGDEBUG,
              "CDVDDemuxFFmpeg: stream {} is not told to be a film in its fields (its start: {} "
              "after {} pictures, {} of them moving, {} combing both ways{}): shown as the stream "
              "says",
              index, NameOf(start), fields->Pictures(), evidence.moving, evidence.neither, said);
}

int CDVDDemuxFFmpeg::ReadFrame(AVPacket* packet)
{
  // Hades: the packets that were read ahead (PrefetchForSoftTelecine()) come first, as read
  if (!m_prefetched.empty())
  {
    AVPacket* ahead = m_prefetched.front();
    m_prefetched.pop_front();
    av_packet_move_ref(packet, ahead);
    av_packet_free(&ahead);
    return 0;
  }

#ifdef HAVE_DVBRIDGE
  if (m_dvBaseIndex >= 0)
  {
    // access units after which the log gets its first line about the join
    static constexpr uint64_t FIRST_REPORT = 600;

    const int result =
        m_dvMerge.Read(m_pFormatContext, m_dvBaseIndex, m_dvEnhancementIndex, packet);
    const CDVLayerMerge::Counts& counts = m_dvMerge.GetCounts();
    if (!m_dvReported && counts.joined + counts.alone >= FIRST_REPORT)
      ReportDVLayers();
    if (counts.offsets != m_dvOffsetsTold)
      TellDVOffset();
    CheckDVLayers();
    return result;
  }
#endif
  return av_read_frame(m_pFormatContext, packet);
}

#ifdef HAVE_LIBBLURAY
void CDVDDemuxFFmpeg::ConvertBlurayTimestamps(DemuxPacket* packet, const AVStream* stream)
{
  // a packet without a position is of the play item of its stream's last packet
  const auto readPos =
      m_blurayReadPos.try_emplace(m_pkt.pkt.stream_index, m_blurayTitleInput->GetReadPos()).first;
  if (m_pkt.pkt.pos >= 0)
    readPos->second = m_blurayReadBase + static_cast<uint64_t>(m_pkt.pkt.pos);

  const auto clip = m_blurayTitleInput->GetClipTime(readPos->second);
  if (!clip)
  {
    // with the disc's menus, a play item not kept at a join keeps the clock of its clip
    if (m_blurayNavigation)
      return;
    if (!m_blurayTitleTimeMissed)
    {
      m_blurayTitleTimeMissed = true;
      CLog::Log(LOGWARNING,
                "CDVDDemuxFFmpeg - a packet of the playlist (byte {}) was read with no play item "
                "known: its timestamps are its clip's, not the playlist's",
                readPos->second);
    }
    return;
  }

  // 90 kHz, as libbluray gives them, to the stream's time base
  constexpr AVRational CLIP_TIME_BASE = {1, 90000};
  const int64_t inTime =
      av_rescale_q(static_cast<int64_t>(clip->inTime), CLIP_TIME_BASE, stream->time_base);
  const int64_t startTime =
      av_rescale_q(static_cast<int64_t>(clip->startTime), CLIP_TIME_BASE, stream->time_base);
  const auto toTitle = [&](int64_t timestamp) -> double
  {
    if (timestamp == AV_NOPTS_VALUE)
      return DVD_NOPTS_VALUE;
    double seconds = static_cast<double>(KODI::BLURAYTIMELINE::TitleTimestamp(
                         timestamp, inTime, startTime, stream->pts_wrap_bits)) *
                     stream->time_base.num / stream->time_base.den;
    // as ConvertTimestamp(): a packet just before the start (its decoding time, a picture
    // presented before the IN time) is put at it
    if (seconds < 0 && seconds + 0.5 > 0)
      seconds = 0;
    return seconds * DVD_TIME_BASE;
  };
  packet->pts = toTitle(m_pkt.pkt.pts);
  packet->dts = toTitle(m_pkt.pkt.dts);
}

void CDVDDemuxFFmpeg::TellBlurayStreams()
{
  using namespace KODI::BLURAYANALYSIS;

  const auto bluray = std::static_pointer_cast<CDVDInputStreamBluray>(m_pInput);
  const Size plane = PgPlane(bluray->GetVideoStreamFormat(-1));
  std::vector<uint8_t> clip;
  bool clipRead = false;

  for (unsigned int i = 0; i < m_pFormatContext->nb_streams; ++i)
  {
    AVStream* stream = m_pFormatContext->streams[i];
    AVCodecParameters* parameters = stream->codecpar;

    // a PG stream is analysed once FFmpeg knows its width, which its first display set gives
    if (parameters->codec_id == AV_CODEC_ID_HDMV_PGS_SUBTITLE && parameters->width == 0 &&
        plane.width > 0)
    {
      parameters->width = plane.width;
      parameters->height = plane.height;
      CLog::Log(LOGDEBUG, "CDVDDemuxFFmpeg::TellBlurayStreams - stream {} (PG): plane of {}x{}", i,
                plane.width, plane.height);
      continue;
    }

    // a video stream is analysed in 20 pictures, or at once where its rate is known
    if ((parameters->codec_id != AV_CODEC_ID_H264 && parameters->codec_id != AV_CODEC_ID_HEVC) ||
        stream->r_frame_rate.num > 0 || stream->avg_frame_rate.num > 0)
      continue;
    Rate playlist;
    if (!bluray->GetVideoStreamRate(stream->id, playlist.num, playlist.den))
      continue;
    if (!clipRead)
    {
      clip = bluray->ReadClipStart(CLIP_START_BYTES);
      clipRead = true;
    }
    const int format = bluray->GetVideoStreamFormat(stream->id);
    const Header header = ReadHeader(
        parameters->codec_id, StartOfStream(clip.data(), clip.size(), stream->id, STREAM_START_BYTES));
    if (GiveRate(format, playlist, header))
    {
      stream->r_frame_rate = stream->avg_frame_rate = AVRational{playlist.num, playlist.den};
      CLog::Log(LOGINFO,
                "CDVDDemuxFFmpeg::TellBlurayStreams - stream {}: {}/{}, as the playlist and the "
                "stream's header declare, given to FFmpeg before its analysis",
                i, playlist.num, playlist.den);
    }
    else
    {
      std::string why;
      if (clip.empty())
        why = "the start of the clip was not read";
      else if (!header.rate.Known())
        why = "no rate read in the stream's header";
      else if (!SameRate(playlist, header.rate))
        why = StringUtils::Format("its header declares {}/{}", header.rate.num, header.rate.den);
      else if (!Progressive(format))
        why = "interlaced video";
      else
        why = "its first picture is not a plain frame";
      CLog::Log(LOGINFO,
                "CDVDDemuxFFmpeg::TellBlurayStreams - stream {}: the playlist's {}/{} not given to "
                "FFmpeg ({}): its analysis measures the rate",
                i, playlist.num, playlist.den, why);
    }
  }
}

void CDVDDemuxFFmpeg::SetBlurayTitleShift(DemuxPacket* packet, const AVStream* stream)
{
  // of the time that names the packet: its presentation time, else its decoding time
  const bool hasPts = m_pkt.pkt.pts != AV_NOPTS_VALUE;
  const int64_t timestamp = hasPts ? m_pkt.pkt.pts : m_pkt.pkt.dts;
  const double given = hasPts ? packet->pts : packet->dts;
  if (timestamp == AV_NOPTS_VALUE || given == DVD_NOPTS_VALUE)
    return;

  // a packet without a position is of the play item of its stream's last packet
  const auto readPos =
      m_blurayReadPos.try_emplace(m_pkt.pkt.stream_index, m_blurayItemInput->GetReadPos()).first;
  if (m_pkt.pkt.pos >= 0)
    readPos->second = m_blurayReadBase + static_cast<uint64_t>(m_pkt.pkt.pos);

  const auto item = m_blurayItemInput->GetPlayItemTime(readPos->second);
  if (!item)
    return;

  // its distance from the IN time of its play item, on the clock of its clip, plus where the play
  // item starts in the title (BlurayTitleTime.h), against the time the packet was given: with the
  // disc's menus the clock of its clip (ConvertTimestamp()), else the title's (ConvertBlurayTimestamps())
  constexpr AVRational CLIP_TIME_BASE = {1, 90000};
  const int64_t inTime =
      av_rescale_q(static_cast<int64_t>(item->inTime), CLIP_TIME_BASE, stream->time_base);
  const int64_t startTime =
      av_rescale_q(static_cast<int64_t>(item->startTime), CLIP_TIME_BASE, stream->time_base);
  packet->titleShift = KODI::BLURAYTIMELINE::TitleShift(
      timestamp, given, inTime, startTime, stream->time_base.num, stream->time_base.den,
      stream->pts_wrap_bits, DVD_TIME_BASE);
}

void CDVDDemuxFFmpeg::MarkBlurayPreroll(DemuxPacket* packet, const AVStream* stream)
{
  // the primary video (PIDs 0x1011 to 0x101f, the streams libbluray gives from before IN), with
  // its time as the transport stream gives it
  if (stream->codecpar->codec_type != AVMEDIA_TYPE_VIDEO || stream->id < 0x1011 ||
      stream->id > 0x101f || m_pkt.pkt.pts == AV_NOPTS_VALUE)
    return;

  // a packet without a position is of the play item of its stream's last packet
  const auto readPos =
      m_blurayReadPos.try_emplace(m_pkt.pkt.stream_index, m_blurayPrerollInput->GetReadPos()).first;
  if (m_pkt.pkt.pos >= 0)
    readPos->second = m_blurayReadBase + static_cast<uint64_t>(m_pkt.pkt.pos);

  const std::optional<uint64_t> inTime =
      m_blurayPrerollInput->GetPresentationStart(readPos->second);
  if (!inTime)
    return;
  constexpr AVRational CLIP_TIME_BASE = {1, 90000};
  const int64_t pts = av_rescale_q(m_pkt.pkt.pts, stream->time_base, CLIP_TIME_BASE);
  if (!KODI::BLURAYPREROLL::BeforeIn(pts, *inTime))
    return;

  packet->decodeOnly = true;
  if (++m_blurayPrerolled <= 3 || m_blurayPrerolled % 100 == 0)
    CLog::Log(LOGINFO,
              "CDVDDemuxFFmpeg: the picture at {:.3f} s of its clip is before the IN time of its "
              "play item ({:.3f} s): decoded for the pictures after it, not presented ({} so far)",
              static_cast<double>(pts) / 90000.0, static_cast<double>(*inTime) / 90000.0,
              m_blurayPrerolled);
}
#endif

void CDVDDemuxFFmpeg::LogReadTimeout() const
{
  // the position libavformat has read up to, as it is kept (avio_tell() could call the seek of the
  // input), and the length of the input: a position far from the end is not an end of the file
  const int64_t position =
      m_pFormatContext && m_pFormatContext->pb ? m_pFormatContext->pb->pos : -1;
  CLog::Log(LOGERROR,
            "CDVDDemuxFFmpeg: no packet could be read from {} within 20 s, with the read at byte "
            "{} of {}: the source stopped delivering data, this is not the end of the file; the "
            "player will take it for the end of the stream",
            CURL::GetRedacted(m_pInput ? m_pInput->GetFileName() : std::string()), position,
            m_pInput ? m_pInput->GetLength() : -1);
}

DemuxPacket* CDVDDemuxFFmpeg::ReadInternal(bool keep)
{
  DemuxPacket* pPacket = NULL;
  // on some cases where the received packet is invalid we will need to return an empty packet (0 length) otherwise the main loop (in CVideoPlayer)
  // would consider this the end of stream and stop.
  bool bReturnEmpty = false;
  // only a timed out read returns an empty packet without dropping input
  bool timedOut = false;
  {
    std::unique_lock lock(m_critSection); // open lock scope
    if (m_pFormatContext)
    {
      // assume we are not eof
      if (m_pFormatContext->pb)
        m_pFormatContext->pb->eof_reached = 0;

      // check for saved packet after a program change
      if (m_pkt.result < 0)
      {
        // keep track if ffmpeg doesn't always set these
        m_pkt.pkt.size = 0;
        m_pkt.pkt.data = NULL;

        // timeout reads after 100ms
        m_timeout.Set(20s);
        m_pkt.result = ReadFrame(&m_pkt.pkt);
        // Hades: the 20 s ended the read, nobody asked for it (Abort(), SetCancelCheck())
        if (m_pkt.result == AVERROR_EXIT && !m_abortRequested && m_timeout.IsTimePast() &&
            !(m_cancelCheck && m_cancelCheck()))
          LogReadTimeout();
        m_timeout.SetInfinite();
#ifdef HAVE_DVBRIDGE
        m_dvLayerChecked = false;
#endif
      }

      if (m_pkt.result == AVERROR(EINTR) || m_pkt.result == AVERROR(EAGAIN))
      {
        // timeout, probably no real error, return empty packet
        bReturnEmpty = true;
        timedOut = true;
      }
      else if (m_pkt.result == AVERROR_EOF)
      {
      }
      else if (m_pkt.result < 0)
      {
        Flush();
      }
      // check size and stream index for being in a valid range
      else if (m_pkt.pkt.size < 0 || m_pkt.pkt.stream_index < 0 ||
               m_pkt.pkt.stream_index >= (int)m_pFormatContext->nb_streams)
      {
        // XXX, in some cases ffmpeg returns a negative packet size
        if (m_pFormatContext->pb && !m_pFormatContext->pb->eof_reached)
        {
          CLog::Log(LOGERROR, "CDVDDemuxFFmpeg::Read() no valid packet");
          bReturnEmpty = true;
          Flush();
        }
        else
          CLog::Log(LOGERROR, "CDVDDemuxFFmpeg::Read() returned invalid packet and eof reached");

        m_pkt.result = -1;
        av_packet_unref(&m_pkt.pkt);
      }
      else
      {
        ParsePacket(&m_pkt.pkt);

        if (IsProgramChange())
        {
          CLog::Log(LOGINFO, "CDVDDemuxFFmpeg::Read() stream change");
          av_dump_format(m_pFormatContext, 0, CURL::GetRedacted(m_pInput->GetFileName()).c_str(),
                         0);

          // update streams
          CreateStreams(m_program);

          pPacket = CDVDDemuxUtils::AllocateDemuxPacket(0);
          pPacket->iStreamId = DMX_SPECIALID_STREAMCHANGE;
          pPacket->demuxerId = GetDemuxerId();

          return pPacket;
        }

        AVStream* stream = m_pFormatContext->streams[m_pkt.pkt.stream_index];

        if (IsTransportStreamReady())
        {
          if (m_program != UINT_MAX)
          {
            /* check so packet belongs to selected program */
            for (unsigned int i = 0; i < m_pFormatContext->programs[m_program]->nb_stream_indexes;
                 i++)
            {
              if (m_pkt.pkt.stream_index ==
                  (int)m_pFormatContext->programs[m_program]->stream_index[i])
              {
                pPacket = CDVDDemuxUtils::AllocateDemuxPacket(m_pkt.pkt.size);
                break;
              }
            }

            if (!pPacket)
              bReturnEmpty = true;
          }
          else
            pPacket = CDVDDemuxUtils::AllocateDemuxPacket(m_pkt.pkt.size);
        }
        else
          bReturnEmpty = true;

        if (pPacket)
        {
          if (m_bAVI && stream->codecpar && stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
          {
            // AVI's always have borked pts, specially if m_pFormatContext->flags includes
            // AVFMT_FLAG_GENPTS so always use dts
            m_pkt.pkt.pts = AV_NOPTS_VALUE;
          }

          // copy contents into our own packet
          pPacket->iSize = m_pkt.pkt.size;

          // maybe we can avoid a memcpy here by detecting where pkt.destruct is pointing too?
          if (m_pkt.pkt.data)
            memcpy(pPacket->pData, m_pkt.pkt.data, pPacket->iSize);

          m_lastPacketPos = m_pkt.pkt.pos; // (Hades: LastPacketPosition())
          pPacket->pts =
              ConvertTimestamp(m_pkt.pkt.pts, stream->time_base.den, stream->time_base.num);
          pPacket->dts =
              ConvertTimestamp(m_pkt.pkt.dts, stream->time_base.den, stream->time_base.num);
#ifdef HAVE_LIBBLURAY
          if (m_blurayTitleInput)
            ConvertBlurayTimestamps(pPacket, stream);
          if (m_blurayPrerollInput)
            MarkBlurayPreroll(pPacket, stream);
          if (m_blurayItemInput)
            SetBlurayTitleShift(pPacket, stream);
#endif
          pPacket->duration = DVD_SEC_TO_TIME((double)m_pkt.pkt.duration * stream->time_base.num /
                                              stream->time_base.den);
          // Hades: whether decoding can start at this packet (DemuxPacket::keyFrame)
          pPacket->keyFrame = (m_pkt.pkt.flags & AV_PKT_FLAG_KEY) != 0;

#ifdef HAVE_DVBRIDGE
          // A packet of two joined tracks says when its enhancement access unit is presented by
          // the difference to its own time, which is the difference between the two times made
          // here only where ConvertTimestamp() moves both alike: not across the start time,
          // where the difference is set right, or left out when no time names the picture.
          // Once for each packet: the one that a seek keeps comes here again with the next read.
          if (m_pkt.pkt.stream_index == m_dvBaseIndex && !m_dvLayerChecked)
          {
            m_dvLayerChecked = true;
            m_dvMerge.CheckLayerTime(&m_pkt.pkt,
                                     [this, stream](int64_t pts)
                                     {
                                       return ConvertTimestamp(pts, stream->time_base.den,
                                                               stream->time_base.num);
                                     });
          }
#endif
          CDVDDemuxUtils::StoreSideData(pPacket, &m_pkt.pkt);

          CDVDInputStream::IDisplayTime* inputStream = m_pInput->GetIDisplayTime();
          if (inputStream)
          {
            int dispTime = inputStream->GetTime();
            if (m_displayTime != dispTime)
            {
              m_displayTime = dispTime;
              if (pPacket->dts != DVD_NOPTS_VALUE)
              {
                m_dtsAtDisplayTime = pPacket->dts;
              }
            }
            if (m_dtsAtDisplayTime != DVD_NOPTS_VALUE && pPacket->dts != DVD_NOPTS_VALUE)
            {
              pPacket->dispTime = m_displayTime;
              pPacket->dispTime += DVD_TIME_TO_MSEC(pPacket->dts - m_dtsAtDisplayTime);
            }
          }

          // used to guess streamlength
          if (pPacket->dts != DVD_NOPTS_VALUE &&
              (pPacket->dts > m_currentPts || m_currentPts == DVD_NOPTS_VALUE))
            m_currentPts = pPacket->dts;
          else if (pPacket->pts != DVD_NOPTS_VALUE &&
              (pPacket->pts > m_currentPts || m_currentPts == DVD_NOPTS_VALUE))
            m_currentPts = pPacket->pts;

          // store internal id until we know the continuous id presented to player
          // the stream might not have been created yet
          pPacket->iStreamId = m_pkt.pkt.stream_index;
        }
        if (!keep)
        {
          m_pkt.result = -1;
          av_packet_unref(&m_pkt.pkt);
        }
      }
    }
  } // end of lock scope
  if (bReturnEmpty && !pPacket)
  {
    pPacket = CDVDDemuxUtils::AllocateDemuxPacket(0);
    pPacket->m_inputDropped = !timedOut;
  }

  if (!pPacket)
    return nullptr;

  // check streams, can we make this a bit more simple?
  if (pPacket->iStreamId >= 0)
  {
    CDemuxStream* stream = GetStream(pPacket->iStreamId);
    if (!stream ||
        stream->pPrivate != m_pFormatContext->streams[pPacket->iStreamId] ||
        stream->codec != m_pFormatContext->streams[pPacket->iStreamId]->codecpar->codec_id)
    {
#ifdef HAVE_DVBRIDGE
      // (a track of a Dolby Vision group whose codec libavformat finds only while reading: the
      // enhancement layer of a transport stream as a private stream, where the input was not
      // analysed before playback; that packet itself is not joined)
      if (stream && stream->pPrivate == m_pFormatContext->streams[pPacket->iStreamId] &&
          m_pFormatContext->streams[pPacket->iStreamId]->codecpar->codec_id == AV_CODEC_ID_HEVC)
        FindLateDVLayers(pPacket->iStreamId);
#endif
      // content has changed, or stream did not yet exist
      stream = AddStream(pPacket->iStreamId);
    }
    // we already check for a valid m_streams[pPacket->iStreamId] above
    else if (stream->type == StreamType::AUDIO)
    {
      CDemuxStreamAudioFFmpeg* audiostream = dynamic_cast<CDemuxStreamAudioFFmpeg*>(stream);
      int codecparChannels =
          m_pFormatContext->streams[pPacket->iStreamId]->codecpar->ch_layout.nb_channels;
      if (audiostream && (audiostream->iChannels != codecparChannels ||
                          audiostream->iSampleRate !=
                              m_pFormatContext->streams[pPacket->iStreamId]->codecpar->sample_rate))
      {
        // content has changed
        stream = AddStream(pPacket->iStreamId);
      }
    }
    else if (stream->type == StreamType::VIDEO)
    {
      if (static_cast<CDemuxStreamVideo*>(stream)->iWidth != m_pFormatContext->streams[pPacket->iStreamId]->codecpar->width ||
          static_cast<CDemuxStreamVideo*>(stream)->iHeight != m_pFormatContext->streams[pPacket->iStreamId]->codecpar->height)
      {
        // content has changed
        stream = AddStream(pPacket->iStreamId);
      }
      if (stream && stream->codec == AV_CODEC_ID_H264)
        pPacket->recoveryPoint = m_seekToKeyFrame;
      m_seekToKeyFrame = false;
      if (stream && stream->codec == AV_CODEC_ID_MPEG2VIDEO)
        ApplyDiscSoftTelecine(stream);
#ifdef HAVE_DVBRIDGE
      ProbeDolbyVision(stream, pPacket->iStreamId, pPacket->pData, pPacket->iSize);
#endif
    }
    if (!stream)
    {
      CDVDDemuxUtils::FreeDemuxPacket(pPacket);
      pPacket = CDVDDemuxUtils::AllocateDemuxPacket(0);
      pPacket->m_inputDropped = true;
      return pPacket;
    }

    // Both sides of this test are ffmpeg stream indices: it has to run before iStreamId is
    // rewritten to the Kodi uniqueId below. Not on a seek probe (keep), which hands the
    // same access unit out again through Read().
    if (!keep && m_offsetMetadata && pPacket->iStreamId == m_offsetStreamIndex &&
        pPacket->pts != DVD_NOPTS_VALUE)
      ReadOffsetMetadata(*pPacket);
    // Hades: ... the parameter sets of the second view of an MV-HEVC track in its first packets
    if (!keep && m_inBandSearch && pPacket->iStreamId == m_inBandStream)
      LookForSecondViewSets(stream, *pPacket);

    pPacket->iStreamId = stream->uniqueId;
    pPacket->demuxerId = GetDemuxerId();
  }
  return pPacket;
}

DemuxPacket* CDVDDemuxFFmpeg::Read()
{
  return ReadInternal(false);
}

bool CDVDDemuxFFmpeg::ReadEnded()
{
  std::unique_lock lock(m_critSection);
  if (!m_pFormatContext || m_pkt.result != AVERROR_EOF || Aborted())
    return false;

  // A demuxer may translate a failed read into EOF. Keep a lower-level
  // I/O error distinct from reaching the last packet in the container.
  const AVIOContext* io = m_pFormatContext->pb;
  return !io || !io->error || io->error == AVERROR_EOF;
}

bool CDVDDemuxFFmpeg::GetMatroskaStream(int streamId, MatroskaStream& out)
{
  std::unique_lock lock(m_critSection);
  if (!m_pFormatContext || !m_pInput || !m_bMatroska || m_checkTransportStream || m_bSup ||
      std::dynamic_pointer_cast<CDVDInputStream::IMenus>(m_pInput))
    return false;
  CDemuxStream* stream = GetStream(streamId);
  if (!stream || stream->type != StreamType::SUBTITLE)
    return false;
  // the streams of the file's tracks come first (matroska_parse_tracks()), its attachments after
  unsigned tracks = 0;
  while (tracks < m_pFormatContext->nb_streams &&
         m_pFormatContext->streams[tracks]->codecpar->codec_type != AVMEDIA_TYPE_ATTACHMENT &&
         !(m_pFormatContext->streams[tracks]->disposition & AV_DISPOSITION_ATTACHED_PIC))
    tracks++;
  for (unsigned i = 0; i < tracks; i++)
  {
    const AVStream* st = m_pFormatContext->streams[i];
    if (st != stream->pPrivate)
      continue;
    out.index = i;
    out.trackStreams = tracks;
    out.timeBaseNum = st->time_base.num;
    out.timeBaseDen = st->time_base.den;
    // as ConvertTimestamp() takes it off for an input stream without menus
    out.startTime = m_pFormatContext->start_time != static_cast<int64_t>(AV_NOPTS_VALUE)
                        ? static_cast<double>(m_pFormatContext->start_time) / AV_TIME_BASE
                        : 0.0;
    return true;
  }
  return false;
}

void CDVDDemuxFFmpeg::FlushInputSeek()
{
  Flush();

#ifdef HAVE_LIBBLURAY
  // mpegts only drops its partial packets when the position changes
  if (m_pInput->IsStreamType(DVDSTREAM_TYPE_BLURAY) && m_ioContext && m_pFormatContext &&
      m_pFormatContext->pb == m_ioContext && !m_ioContext->seekable)
  {
    m_blurayReadBase += m_ioContext->pos;
    m_ioContext->pos = 0;
  }
#endif
}

bool CDVDDemuxFFmpeg::CanSeek()
{
  return m_pInput && (m_pInput->GetIPosTime() || m_pInput->Seek(0, DVDSTREAM_SEEK_POSSIBLE) ||
                      m_pInput->IsStreamType(DVDSTREAM_TYPE_FFMPEG));
}

bool CDVDDemuxFFmpeg::SeekTime(double time, bool backwards, double* startpts)
{
  bool hitEnd = false;

  if (!m_pInput)
    return false;

  if (time < 0)
  {
    time = 0;
    hitEnd = true;
  }

  m_pkt.result = -1;
  av_packet_unref(&m_pkt.pkt);
  ClearPrefetched();
#ifdef HAVE_DVBRIDGE
  m_dvMerge.Clear();
#endif

  CDVDInputStream::IPosTime* ist = m_pInput->GetIPosTime();
  if (ist)
  {
    if (!ist->PosTime(static_cast<int>(time)))
      return false;

    if (startpts)
      *startpts = DVD_NOPTS_VALUE;

    FlushInputSeek();

    return true;
  }

  if (!CanSeek())
  {
    CLog::Log(LOGDEBUG, "{} - input stream reports it is not seekable", __FUNCTION__);
    return false;
  }

  int64_t seek_pts = (int64_t)time * (AV_TIME_BASE / 1000);
  bool ismp3 = m_pFormatContext->iformat && (strcmp(m_pFormatContext->iformat->name, "mp3") == 0);

  if (m_checkTransportStream)
  {
    XbmcThreads::EndTime<> timer(1000ms);

    while (!IsTransportStreamReady())
    {
      DemuxPacket* pkt = Read();
      if (pkt)
        CDVDDemuxUtils::FreeDemuxPacket(pkt);
      else
        KODI::TIME::Sleep(10ms);
      m_pkt.result = -1;
      av_packet_unref(&m_pkt.pkt);

      if (timer.IsTimePast())
      {
        CLog::Log(LOGERROR, "CDVDDemuxFFmpeg::{} - Timed out waiting for video to be ready",
                  __FUNCTION__);
        return false;
      }
    }

    AVStream* st = m_pFormatContext->streams[m_seekStream];
    seek_pts = av_rescale(static_cast<int64_t>(m_startTime + time / 1000), st->time_base.den,
                          st->time_base.num);
  }
  else if (m_pFormatContext->start_time != (int64_t)AV_NOPTS_VALUE && !ismp3 && !m_bSup)
    seek_pts += m_pFormatContext->start_time;

  int ret;
  {
    std::unique_lock lock(m_critSection);

    // mp3 and .sup get no start_time added to seek_pts above, so the threshold has none either
    int64_t starttime = (ismp3 || m_bSup) ? 0 : m_pFormatContext->start_time;
    if (m_checkTransportStream)
    {
      AVStream* st = m_pFormatContext->streams[m_seekStream];
      starttime =
          av_rescale(static_cast<int64_t>(m_startTime), st->time_base.num, st->time_base.den);
    }

    // an unknown timing is AV_NOPTS_VALUE, i.e. INT64_MIN, and would put the threshold
    // below every possible target
    const bool timingsKnown =
        m_pFormatContext->duration > 0 && starttime != static_cast<int64_t>(AV_NOPTS_VALUE);
    const bool beyondEof = timingsKnown && seek_pts >= (m_pFormatContext->duration + starttime);

    // a duration derived from the bitrate undershoots on VBR content, so it is no boundary
    // to decide a seek on
    const bool durationIsMeasured =
        m_pFormatContext->duration_estimation_method != AVFMT_DURATION_FROM_BITRATE;

    // past the end there is no index entry to seek to, so av_seek_frame() scans the rest of
    // the file packet by packet before failing - minutes on a network source. The outcome is
    // known here, so skip it. Not for transport streams (target in ticks vs duration in
    // AV_TIME_BASE units) or realtime sources (the file may have grown past its duration).
    const bool skipSeek =
        beyondEof && durationIsMeasured && !m_checkTransportStream && !m_pInput->IsRealtime();

    if (skipSeek)
    {
      CLog::Log(LOGDEBUG,
                "CDVDDemuxFFmpeg::{} - target {} is past the end of the stream, skipping the seek",
                __FUNCTION__, seek_pts);
      ret = -1;
    }
    else
      ret = av_seek_frame(m_pFormatContext, m_seekStream, seek_pts,
                          backwards ? AVSEEK_FLAG_BACKWARD : 0);

    // a .sup target gets no start time (above), so a seek back to the start or to an early
    // chapter can lie before the first packet, where a backward seek fails: the file kept its
    // place and the subtitles in between were not shown. The first packet after it is the place.
    if (ret < 0 && backwards && m_bSup &&
        m_pFormatContext->start_time != static_cast<int64_t>(AV_NOPTS_VALUE) &&
        seek_pts < m_pFormatContext->start_time)
      ret = av_seek_frame(m_pFormatContext, m_seekStream, seek_pts, 0);
#ifdef HAVE_DVBRIDGE
    // what was read above, while the transport stream was not ready, is from before the seek
    m_dvMerge.Clear();
#endif

    if (ret < 0)
    {
      // demuxer can return failure, if seeking behind eof
      if (beyondEof)
      {
        // force eof
        // files of realtime streams may grow
        if (!m_pInput->IsRealtime())
        {
          m_pInput->Close();
          // drop what was read ahead from the input, or it is still played out
          if (m_ioContext)
          {
            avio_flush(m_ioContext);
            avformat_flush(m_pFormatContext);
          }
        }
        else
          ret = 0;
      }
      else if (m_pInput->IsEOF())
        ret = 0;
    }

    if (ret >= 0)
    {
      if (!(m_pFormatContext->iformat->flags & AVFMT_NOTIMESTAMPS))
        m_seekToKeyFrame = true;
      m_currentPts = DVD_NOPTS_VALUE;
    }
  }

  if (ret >= 0)
  {
    XbmcThreads::EndTime<> timer(1000ms);
    while (m_currentPts == DVD_NOPTS_VALUE && !timer.IsTimePast())
    {
      m_pkt.result = -1;
      av_packet_unref(&m_pkt.pkt);

      DemuxPacket* pkt = ReadInternal(true);
      if (!pkt)
      {
        KODI::TIME::Sleep(10ms);
        continue;
      }
      CDVDDemuxUtils::FreeDemuxPacket(pkt);
    }
  }

  if (m_currentPts == DVD_NOPTS_VALUE)
    CLog::Log(LOGDEBUG, "{} - unknown position after seek", __FUNCTION__);
  else
    CLog::Log(LOGDEBUG, "{} - seek ended up on time {}", __FUNCTION__,
              (int)(m_currentPts / DVD_TIME_BASE * 1000));

  // in this case the start time is requested time
  if (startpts)
    *startpts = DVD_MSEC_TO_TIME(time);

  if (ret >= 0)
  {
    if (!hitEnd)
      return true;
    else
      return false;
  }
  else
    return false;
}

bool CDVDDemuxFFmpeg::KeyFramesAround(double time,
                                      KODI::VIDEOPLAYER::PLAY_FROM_PICTURE::KeyFrames& keys)
{
  std::unique_lock lock(m_critSection);
  if (time < 0 || !m_pFormatContext || !m_pFormatContext->iformat || m_checkTransportStream)
    return false;
  const std::string_view format = m_pFormatContext->iformat->name;
  const bool mp4 = format.starts_with("mov");
  if (!mp4 && !format.starts_with("matroska"))
    return false;
  const int index =
      m_seekStream >= 0 ? m_seekStream : av_find_default_stream_index(m_pFormatContext);
  if (index < 0 || index >= static_cast<int>(m_pFormatContext->nb_streams))
    return false;
  AVStream* st = m_pFormatContext->streams[index];
  if (st->codecpar->codec_type != AVMEDIA_TYPE_VIDEO || st->time_base.num <= 0)
    return false;

  // the time that SeekTime() gives av_seek_frame(), and what that makes of it
  int64_t target = static_cast<int64_t>(time) * (AV_TIME_BASE / 1000);
  if (m_pFormatContext->start_time != static_cast<int64_t>(AV_NOPTS_VALUE))
    target += m_pFormatContext->start_time;
  target =
      av_rescale(target, st->time_base.den, AV_TIME_BASE * static_cast<int64_t>(st->time_base.num));
  // The index of an MP4 has the times at which its pictures are decoded, and the seek takes from the
  // target how much later they are shown, which the first one tells. That of a Matroska file has the
  // times at which they are shown.
  if (const AVIndexEntry* first = avformat_index_get_entry(st, 0);
      mp4 && first && st->start_time != static_cast<int64_t>(AV_NOPTS_VALUE))
    target -= std::max<int64_t>(0, st->start_time - first->timestamp);

  const AVIndexEntry* before =
      avformat_index_get_entry_from_timestamp(st, target, AVSEEK_FLAG_BACKWARD);
  if (!before || before->timestamp > target)
    return false;
  keys = {};
  keys.before = static_cast<double>(target - before->timestamp) * av_q2d(st->time_base);
  double rate = m_pFormatContext->bit_rate / 8.0;
  if (const AVIndexEntry* after = avformat_index_get_entry_from_timestamp(st, target, 0);
      after && after->timestamp >= target)
  {
    keys.after = static_cast<double>(after->timestamp - target) * av_q2d(st->time_base);
    keys.afterPos = after->pos;
    if (after->pos > before->pos && after->timestamp > before->timestamp)
      rate = static_cast<double>(after->pos - before->pos) / (keys.before + keys.after);
  }
  // The sound that goes with the picture is stored a little before it, and is read too: up to 1.5 s in
  // an MP4, and the second layer or view of a Matroska file up to 0.2 s.
  keys.beforePos = std::max<int64_t>(
      0, before->pos - static_cast<int64_t>(std::max(0.0, rate) * (mp4 ? 2.0 : 0.25)));
  return true;
}

// Hades: the parts of a file whose times start again share their times: a seek in time lands in any of them
// (measured with FFmpeg: in a transport stream of two parts with the same times, a time of the first part was
// found in the second). The player knows where the part it wants lies (KODI::VIDEOPLAYER::TIMELINE_MAP): this
// finds the time there by halving the bytes, from the first timed packet after each position, and stops a
// second before the time asked, so that the key picture it needs is read; an accurate seek drops what is before
// it, as after any seek.
bool CDVDDemuxFFmpeg::SeekTimeWithin(double time, int64_t first, int64_t end, double* startpts)
{
  if (!m_pInput || !m_pFormatContext || !m_pFormatContext->pb || m_pInput->GetIPosTime())
    return false;
  if (end < 0)
    end = avio_size(m_pFormatContext->pb);
  if (first < 0 || end <= first)
    return false;

  constexpr int64_t CLOSE_ENOUGH = 64 * 1024;
  constexpr int MAX_STEPS = 48;
  constexpr int MAX_PACKETS = 2000;
  const double target = DVD_MSEC_TO_TIME(time) - DVD_SEC_TO_TIME(1);
  const auto timeAt = [this](int64_t pos) -> double
  {
    if (!SeekByte(pos))
      return DVD_NOPTS_VALUE;
    for (int n = 0; n < MAX_PACKETS; ++n)
    {
      DemuxPacket* pkt = ReadInternal(true);
      if (!pkt)
        return DVD_NOPTS_VALUE;
      const double dts = pkt->dts != DVD_NOPTS_VALUE ? pkt->dts : pkt->pts;
      CDVDDemuxUtils::FreeDemuxPacket(pkt);
      if (dts != DVD_NOPTS_VALUE)
        return dts;
    }
    return DVD_NOPTS_VALUE;
  };

  ClearPrefetched();
  int64_t lo = first, hi = end;
  for (int step = 0; step < MAX_STEPS && hi - lo > CLOSE_ENOUGH; ++step)
  {
    const int64_t mid = lo + (hi - lo) / 2;
    const double at = timeAt(mid);
    if (at == DVD_NOPTS_VALUE || at > target)
      hi = mid;
    else
      lo = mid;
  }
  if (!SeekByte(lo))
    return false;
  if (!(m_pFormatContext->iformat->flags & AVFMT_NOTIMESTAMPS))
    m_seekToKeyFrame = true;
  if (startpts)
    *startpts = DVD_MSEC_TO_TIME(time);
  CLog::Log(LOGDEBUG, "{} - {:.3f} s sought within bytes {} to {}: from byte {}", __FUNCTION__,
            time / 1000, first, end, lo);
  return true;
}

namespace
{
// Hades: what ScanTimeline() reads: the player's own input (a file of this machine or of the local network), or,
// for an internet source, a file of its own that a thread reads while the player opens and plays the source; it
// stops at the end of its time, or when the demuxer ends
struct TimelineScanInput
{
  CDVDDemuxFFmpeg* demuxer = nullptr; //!< the player's input (dvd_file_read(), dvd_file_seek())
  XFILE::CFile* file = nullptr; //!< or a file of its own
  const std::atomic<bool>* abort = nullptr;
  std::chrono::steady_clock::time_point deadline;
};

int timeline_scan_interrupt(void* opaque)
{
  const auto* in = static_cast<const TimelineScanInput*>(opaque);
  return std::chrono::steady_clock::now() > in->deadline || (in->abort && *in->abort) ||
                 (in->demuxer && interrupt_cb(in->demuxer))
             ? 1
             : 0;
}

int timeline_scan_read(void* opaque, uint8_t* buf, int size)
{
  auto* in = static_cast<TimelineScanInput*>(opaque);
  if (!in->file)
    return dvd_file_read(in->demuxer, buf, size);
  if (timeline_scan_interrupt(opaque))
    return AVERROR_EXIT;
  const ssize_t n = in->file->Read(buf, static_cast<size_t>(size));
  return n > 0 ? static_cast<int>(n) : n == 0 ? AVERROR_EOF : AVERROR(EIO);
}

int64_t timeline_scan_seek(void* opaque, int64_t pos, int whence)
{
  auto* in = static_cast<TimelineScanInput*>(opaque);
  if (!in->file)
    return dvd_file_seek(in->demuxer, pos, whence);
  if (timeline_scan_interrupt(opaque))
    return AVERROR_EXIT;
  if (whence == AVSEEK_SIZE)
    return in->file->GetLength();
  return in->file->Seek(pos, whence & ~AVSEEK_FORCE);
}

//! what a scan needs of the file, copied: a scan of its own thread outlives the player's context (the re-open of a
//! transport stream)
struct TimelineScanJob
{
  const AVInputFormat* format = nullptr;
  int refId = -1;
  AVMediaType refType = AVMEDIA_TYPE_UNKNOWN;
  int64_t begin = 0;
  int64_t size = 0;
  KODI::VIDEOPLAYER::TIMELINE_MAP::ScanLimits limits;
  int64_t duration = AV_NOPTS_VALUE; //!< libavformat's (AV_TIME_BASE)
  int64_t startTime = AV_NOPTS_VALUE;
};

// Hades: the scan of a transport or program stream (KODI::VIDEOPLAYER::TIMELINE_MAP::CTimelineScan) with a format
// context and a buffer of its own on \p in, and the time between its first and last timestamps
CDVDDemuxFFmpeg::TimelineScanOutcome RunTimelineScan(const TimelineScanJob& job,
                                                     TimelineScanInput& in)
{
  using namespace KODI::VIDEOPLAYER::TIMELINE_MAP;
  CDVDDemuxFFmpeg::TimelineScanOutcome outcome;

  // a format context of its own, of the same format, on the input from its start
  constexpr int SCAN_BUFFER_SIZE = 32768;
  auto* buffer = static_cast<uint8_t*>(av_malloc(SCAN_BUFFER_SIZE));
  AVIOContext* io = buffer ? avio_alloc_context(buffer, SCAN_BUFFER_SIZE, 0, &in,
                                                timeline_scan_read, nullptr, timeline_scan_seek)
                           : nullptr;
  AVFormatContext* scan = io ? avformat_alloc_context() : nullptr;
  if (scan && timeline_scan_seek(&in, 0, SEEK_SET) == 0)
  {
    scan->pb = io;
    scan->flags |= AVFMT_FLAG_CUSTOM_IO;
    scan->interrupt_callback = {timeline_scan_interrupt, &in};
    outcome.opened =
        avformat_open_input(&scan, "", job.format, nullptr) >= 0; // (frees it on a failure)
  }
  else if (scan)
    avformat_free_context(scan);
  if (!outcome.opened)
    scan = nullptr;

  AVPacket* pkt = outcome.opened ? av_packet_alloc() : nullptr;
  constexpr int64_t MAX_BYTES_TO_FIRST = 8 * 1024 * 1024;
  // the next packet read: 1 a packet of the reference stream with a time (in \p out), 0 another one, -1 the end
  // of the file, -2 an error or the end of the time
  const auto readOne = [&](Packet& out, int64_t& bytes) -> int
  {
    if (!pkt || timeline_scan_interrupt(&in))
      return -2;
    const int ret = av_read_frame(scan, pkt);
    if (ret == AVERROR_EOF)
      return -1;
    if (ret < 0)
      return -2;
    bytes += pkt->size;
    const AVStream* st = scan->streams[pkt->stream_index];
    const int64_t t = pkt->dts != AV_NOPTS_VALUE ? pkt->dts : pkt->pts;
    const bool timed = st->id == job.refId && st->codecpar->codec_type == job.refType &&
                       t != AV_NOPTS_VALUE && pkt->pos >= 0;
    // (the times of the file: TimelineJumps() gives them on the demuxer's time, whose origin a
    // transport stream only has after its first packets)
    if (timed)
      out = {pkt->pos,
             static_cast<double>(t) * st->time_base.num / st->time_base.den * DVD_TIME_BASE,
             static_cast<double>(pkt->duration) * st->time_base.num / st->time_base.den *
                 DVD_TIME_BASE};
    av_packet_unref(pkt);
    return timed ? 1 : 0;
  };

  Reader reader;
  reader.expired = [&in]() { return timeline_scan_interrupt(&in) != 0; };
  reader.first = [&](int64_t pos) -> std::optional<Packet>
  {
    if (av_seek_frame(scan, -1, pos, AVSEEK_FLAG_BYTE) < 0)
      return std::nullopt;
    Packet p{};
    int64_t bytes = 0;
    while (bytes <= MAX_BYTES_TO_FIRST)
    {
      const int got = readOne(p, bytes);
      if (got == 1)
        return p;
      if (got < 0)
        break;
    }
    return std::nullopt;
  };
  reader.walk = [&](int64_t from, int64_t to, const std::function<void(const Packet&)>& packet)
  {
    if (av_seek_frame(scan, -1, from, AVSEEK_FLAG_BYTE) < 0)
      return false;
    Packet p{};
    int64_t bytes = 0;
    while (bytes <= to - from + MAX_BYTES_TO_FIRST)
    {
      const int got = readOne(p, bytes);
      if (got == -1)
        return true;
      if (got == -2)
        return false;
      if (got == 1)
      {
        packet(p);
        if (p.pos > to)
          return true;
      }
    }
    return true;
  };

  ScanResult result;
  if (outcome.opened)
    result = CTimelineScan(reader, job.limits).Scan(job.begin, job.size);
  outcome.jumps = result.jumps;
  outcome.reads = result.reads;
  outcome.complete = result.complete;
  // from the first to the last timestamp; also where no jump was found, for those that playback finds
  // (TimelineLength())
  if (job.duration > 0 && job.duration != AV_NOPTS_VALUE)
    outcome.span = static_cast<double>(job.duration) * DVD_TIME_BASE / AV_TIME_BASE;
  else if (outcome.opened && job.startTime != AV_NOPTS_VALUE)
  {
    // libavformat found no duration (the last part has times before the first one): the end of the file
    double end = DVD_NOPTS_VALUE;
    reader.walk(std::max(job.begin, job.size - 1024 * 1024), job.size,
                [&end](const Packet& p)
                {
                  if (end == DVD_NOPTS_VALUE || p.dts + p.duration > end)
                    end = p.dts + p.duration;
                });
    if (end != DVD_NOPTS_VALUE)
      outcome.span = end - static_cast<double>(job.startTime) * DVD_TIME_BASE / AV_TIME_BASE;
  }

  av_packet_free(&pkt);
  if (scan)
    avformat_close_input(&scan); // (not the input)
  if (io)
  {
    av_freep(&io->buffer);
    avio_context_free(&io);
  }
  else
    av_free(buffer);
  return outcome;
}
} // namespace

// Hades: the jumps of the times of a transport or program stream, found when it is opened without reading all of it
// (KODI::VIDEOPLAYER::TIMELINE_MAP::CTimelineScan). libavformat's duration of such a file is the time between its
// first and last timestamps: where the times start again, the length of the last part; where they jump forward,
// with the jump. The player showed that length, and a seek past it ended the playback (SeekTime(): beyond the
// end, the input is closed); a part not met yet was not in the map of the player. Only for a file read through
// its own input (not a disc, a live or growing source, an input stream add-on or PVR), seekable, of a known size,
// whose duration libavformat took from its timestamps (MPEG-TS and MPEG-PS).
// A file of this machine or of the local network is scanned here, before playback: with a format context and a
// buffer of its own on the same input, so that nothing of the player's context changes (a byte seek of that one
// would flush its read state, and the first packets would lose the times libavformat gives them), and the input is
// put back where the player's buffer ends. An internet source is scanned by a thread on a file of its own, with
// fewer positions: each position read is a new request to the server, whose round trips the opening would wait
// for (up to 3 s with 200 ms between this machine and the server); the jumps it finds are taken by the player when
// it ends (TimelineReady()).
void CDVDDemuxFFmpeg::ScanTimeline()
{
  using namespace KODI::VIDEOPLAYER::TIMELINE_MAP;
  StopTimelineScan();
  {
    std::unique_lock lock(m_timelineSection);
    m_timelineJumps.clear();
    m_timelineLength = -1;
    m_timelineSpan.reset();
  }

  AVFormatContext* ctx = m_pFormatContext;
  if (!ctx || !ctx->pb || ctx->pb != m_ioContext || !m_pInput ||
      !m_pInput->IsStreamType(DVDSTREAM_TYPE_FILE) || m_pInput->IsRealtime() ||
      m_pInput->GetIPosTime() || ctx->duration_estimation_method != AVFMT_DURATION_FROM_PTS ||
      !(ctx->pb->seekable & AVIO_SEEKABLE_NORMAL))
    return;
  const int64_t begin = avio_tell(ctx->pb);
  const int64_t size = avio_size(ctx->pb);
  const int64_t resume = ctx->pb->pos; // where the input is for the player's buffer
  if (begin < 0 || size <= begin || resume < 0)
    return;

  // the reference stream: the first video stream that is read, else the first audio stream
  int ref = -1;
  for (const AVMediaType type : {AVMEDIA_TYPE_VIDEO, AVMEDIA_TYPE_AUDIO})
  {
    for (unsigned int i = 0; ref < 0 && i < ctx->nb_streams; ++i)
    {
      const AVStream* st = ctx->streams[i];
      if (st->codecpar->codec_type == type && st->discard < AVDISCARD_ALL &&
          !(st->disposition & AV_DISPOSITION_ATTACHED_PIC))
        ref = static_cast<int>(i);
    }
  }

  if (ref < 0)
    return;

  TimelineScanJob job;
  job.format = ctx->iformat;
  job.refId = ctx->streams[ref]->id;
  job.refType = ctx->streams[ref]->codecpar->codec_type;
  job.begin = begin;
  job.size = size;
  job.duration = ctx->duration;
  job.startTime = ctx->start_time;
  const auto started = std::chrono::steady_clock::now();

  if (!URIUtils::IsInternetStream(m_pInput->GetFileName()))
  {
    TimelineScanInput in;
    in.demuxer = this;
    in.deadline = started + 1500ms;
    const TimelineScanOutcome outcome = RunTimelineScan(job, in);
    // the input where the player's buffer left it
    if (m_pInput->Seek(resume, SEEK_SET) != resume)
      CLog::Log(LOGERROR, "{} - the input could not go back to byte {}", __FUNCTION__, resume);
    ApplyTimelineScan(outcome, started, false);
    return;
  }

  // an internet source: a thread with a file of its own, so that neither the opening nor the playback waits
  // (Hades: not from a server that refused a second connection to a file, XFILE::CHttpSourceMemory:
  // it refuses this one while the player reads, and its refusal is taken for an address that ran
  // out, asked again of the resolver that sent to it. As when the file cannot be opened again.)
  if (XFILE::CHttpSourceMemory::AllowsOneConnectionFor(m_pInput->GetFileName()))
  {
    CLog::Log(LOGDEBUG, "CDVDDemuxFFmpeg::ScanTimeline - not opened again: the server of the file "
                        "allows one connection to it, which the player has");
    TimelineScanOutcome outcome;
    if (job.duration > 0 && job.duration != AV_NOPTS_VALUE)
      outcome.span = static_cast<double>(job.duration) * DVD_TIME_BASE / AV_TIME_BASE;
    ApplyTimelineScan(outcome, started, false);
    return;
  }
  job.limits.samples = 8;
  job.limits.maxReads = 40;
  m_timelineAbort = false;
  m_timelinePending = true;
  m_timelineDeadline = started + TIMELINE_SCAN_TIME_INTERNET;
  m_timelineThread = std::thread(
      [this, job, url = m_pInput->GetURL(), started]()
      {
        TimelineScanOutcome outcome;
        XFILE::CFile file;
        TimelineScanInput in;
        in.file = &file;
        in.abort = &m_timelineAbort;
        in.deadline = started + TIMELINE_SCAN_TIME_INTERNET;
        if (file.Open(url, XFILE::READ_TRUNCATED | XFILE::READ_NO_CACHE))
        {
          // (a read that waits for the network ends when the demuxer ends)
          file.IoControl(XFILE::IOControl::READ_ABORT,
                         const_cast<std::atomic<bool>*>(&m_timelineAbort));
          if (!m_timelineAbort)
            outcome = RunTimelineScan(job, in);
          file.Close();
        }
        else
          CLog::Log(LOGDEBUG,
                    "CDVDDemuxFFmpeg::ScanTimeline - the source could not be opened again");
        if (!outcome.span && job.duration > 0 && job.duration != AV_NOPTS_VALUE)
          outcome.span = static_cast<double>(job.duration) * DVD_TIME_BASE / AV_TIME_BASE;
        if (!m_timelineAbort)
          ApplyTimelineScan(outcome, started, true);
        m_timelinePending = false;
      });
}

void CDVDDemuxFFmpeg::ApplyTimelineScan(const TimelineScanOutcome& outcome,
                                        std::chrono::steady_clock::time_point started,
                                        bool background)
{
  using namespace KODI::VIDEOPLAYER::TIMELINE_MAP;
  int length = -1;
  if (!outcome.jumps.empty() && outcome.span)
  {
    const double parts = *outcome.span - Gap(outcome.jumps);
    if (parts > 0.0)
      length = static_cast<int>(DVD_TIME_TO_MSEC(parts));
  }
  {
    std::unique_lock lock(m_timelineSection);
    m_timelineJumps = outcome.jumps;
    m_timelineSpan = outcome.span;
    m_timelineLength = length;
  }

  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - started)
                      .count();
  const char* where = background ? ", in the background" : "";
  if (outcome.jumps.empty())
  {
    CLog::Log(
        LOGDEBUG,
        "CDVDDemuxFFmpeg::ScanTimeline - no jump in the times of the file ({} reads, {} ms{}{})",
        outcome.reads, ms, where,
        !outcome.opened ? ", not read" : (outcome.complete ? "" : ", cut short by its limits"));
    return;
  }
  CLog::Log(
      LOGINFO,
      "CDVDDemuxFFmpeg::ScanTimeline - the times of the file jump {} time(s): its parts last "
      "{:.3f} s, the time between its first and last timestamps is {:.3f} s ({} reads, {} ms{}{})",
      outcome.jumps.size(), length / 1000.0, outcome.span ? *outcome.span / DVD_TIME_BASE : 0.0,
      outcome.reads, ms, where, outcome.complete ? "" : ", cut short by its limits");
  for (const Jump& j : outcome.jumps)
    CLog::Log(LOGDEBUG,
              "CDVDDemuxFFmpeg::ScanTimeline - at byte {}: from {:.3f} s to {:.3f} s of the file",
              j.bytes, j.end / DVD_TIME_BASE, j.first / DVD_TIME_BASE);
}

// Hades: the scan of an internet source ends at once (its reads that wait for the network, too), and its
// thread is joined
void CDVDDemuxFFmpeg::StopTimelineScan()
{
  if (!m_timelineThread.joinable())
    return;
  m_timelineAbort = true;
  m_timelineThread.join();
  m_timelinePending = false;
}

void CDVDDemuxFFmpeg::WaitTimelineScan()
{
  if (!m_timelinePending)
    return;
  const auto waited = std::chrono::steady_clock::now();
  while (m_timelinePending && std::chrono::steady_clock::now() < m_timelineDeadline + 500ms &&
         !Aborted())
    KODI::TIME::Sleep(10ms);
  CLog::Log(LOGDEBUG, "{} - waited {} ms for the scan of the file{}", __FUNCTION__,
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                  waited)
                .count(),
            m_timelinePending ? ", which goes on" : "");
}

void CDVDDemuxFFmpeg::PrepareTimeline()
{
  WaitTimelineScan();
  {
    std::unique_lock lock(m_timelineSection);
    if (m_timelineJumps.empty())
      return;
  }
  if (TimelineReady() || !m_pFormatContext)
    return;
  XbmcThreads::EndTime<> timer(1000ms);
  while (!IsTransportStreamReady())
  {
    DemuxPacket* pkt = Read();
    if (pkt)
      CDVDDemuxUtils::FreeDemuxPacket(pkt);
    else
      KODI::TIME::Sleep(10ms);
    m_pkt.result = -1;
    av_packet_unref(&m_pkt.pkt);
    if (timer.IsTimePast())
    {
      CLog::Log(LOGDEBUG, "{} - the transport stream gave no time in time", __FUNCTION__);
      return;
    }
  }
}

// Hades: the jumps found by ScanTimeline(), on the demuxer's time (ConvertTimestamp(), as its packets)
std::vector<KODI::VIDEOPLAYER::TIMELINE_MAP::Jump> CDVDDemuxFFmpeg::TimelineJumps()
{
  std::vector<KODI::VIDEOPLAYER::TIMELINE_MAP::Jump> jumps;
  if (!m_pFormatContext)
    return jumps;
  std::vector<KODI::VIDEOPLAYER::TIMELINE_MAP::Jump> found;
  {
    std::unique_lock lock(m_timelineSection);
    found = m_timelineJumps;
  }
  for (const auto& j : found)
    jumps.push_back({ConvertTimestamp(static_cast<int64_t>(j.end), DVD_TIME_BASE, 1),
                     ConvertTimestamp(static_cast<int64_t>(j.first), DVD_TIME_BASE, 1), j.bytes});
  return jumps;
}

bool CDVDDemuxFFmpeg::SeekByte(int64_t pos)
{
  std::unique_lock lock(m_critSection);
  int ret = av_seek_frame(m_pFormatContext, -1, pos, AVSEEK_FLAG_BYTE);

  if (ret >= 0)
    m_currentPts = DVD_NOPTS_VALUE;

  m_pkt.result = -1;
  av_packet_unref(&m_pkt.pkt);
#ifdef HAVE_DVBRIDGE
  m_dvMerge.Clear();
#endif

  return (ret >= 0);
}

int CDVDDemuxFFmpeg::GetStreamLength()
{
  if (!m_pFormatContext)
    return 0;

  // Hades: the length of the parts of a file whose times jump (ScanTimeline())
  {
    std::unique_lock lock(m_timelineSection);
    if (m_timelineLength > 0)
      return m_timelineLength;
  }

  if (m_pFormatContext->duration < 0 ||
      m_pFormatContext->duration == AV_NOPTS_VALUE)
    return 0;

  return (int)(m_pFormatContext->duration / (AV_TIME_BASE / 1000));
}

// Hades: a jump of the times that ScanTimeline() did not see (shorter than the distance between two of the
// positions it reads, or two jumps that cancel out) is met by playback, which puts it in its map
// (KODI::VIDEOPLAYER::TIMELINE_MAP::CTimelineMap::FoundGap()): the length of the parts is the time between the
// first and the last timestamps less every jump, those of the scan and those of playback
int CDVDDemuxFFmpeg::TimelineLength(double found)
{
  double length = 0.0;
  {
    std::unique_lock lock(m_timelineSection);
    if (found != 0.0 && m_timelineSpan && m_pFormatContext)
      length = *m_timelineSpan - KODI::VIDEOPLAYER::TIMELINE_MAP::Gap(m_timelineJumps) - found;
  }
  return length > 0.0 ? static_cast<int>(DVD_TIME_TO_MSEC(length)) : GetStreamLength();
}

/**
 * @brief Finds stream based on unique id
 */
CDemuxStream* CDVDDemuxFFmpeg::GetStream(int iStreamId) const
{
  auto it = m_streams.find(iStreamId);
  if (it != m_streams.end())
    return it->second;

  return nullptr;
}

std::vector<CDemuxStream*> CDVDDemuxFFmpeg::GetStreams() const
{
  std::vector<CDemuxStream*> streams;

  streams.reserve(m_streams.size());
  for (auto& iter : m_streams)
    streams.push_back(iter.second);

  return streams;
}

int CDVDDemuxFFmpeg::GetNrOfStreams() const
{
  return static_cast<int>(m_streams.size());
}

int CDVDDemuxFFmpeg::GetPrograms(std::vector<ProgramInfo>& programs)
{
  programs.clear();
  if (!m_pFormatContext || m_pFormatContext->nb_programs <= 1)
    return 0;

  for (unsigned int i = 0; i < m_pFormatContext->nb_programs; i++)
  {
    std::ostringstream os;
    ProgramInfo prog;
    prog.id = i;
    os << i;
    prog.name = os.str();
    if (i == m_program)
      prog.playing = true;

    if (!m_pFormatContext->programs[i]->metadata)
      continue;

    AVDictionaryEntry* tag = av_dict_get(m_pFormatContext->programs[i]->metadata, "", nullptr, AV_DICT_IGNORE_SUFFIX);
    while (tag)
    {
      os << " - " << tag->key << ": " << tag->value;
      tag = av_dict_get(m_pFormatContext->programs[i]->metadata, "", tag, AV_DICT_IGNORE_SUFFIX);
    }
    prog.name = os.str();
    programs.push_back(prog);
  }
  return static_cast<int>(programs.size());
}

void CDVDDemuxFFmpeg::SetProgram(int progId)
{
  m_newProgram = progId;
}

double CDVDDemuxFFmpeg::SelectAspect(AVStream* st, bool& forced)
{
  // trust matroska container
  if (m_bMatroska && st->sample_aspect_ratio.num != 0)
  {
    forced = true;
    double dar = av_q2d(st->sample_aspect_ratio);
    // for stereo modes, use codec aspect ratio
    AVDictionaryEntry* entry = av_dict_get(st->metadata, "stereo_mode", NULL, 0);
    if (entry)
    {
      if (strcmp(entry->value, "left_right") == 0 || strcmp(entry->value, "right_left") == 0)
        dar /= 2;
      else if (strcmp(entry->value, "top_bottom") == 0 || strcmp(entry->value, "bottom_top") == 0)
        dar *= 2;
    }
    return dar;
  }

  /* if stream aspect is 1:1 or 0:0 use codec aspect */
  if ((st->sample_aspect_ratio.den == 1 || st->sample_aspect_ratio.den == 0) &&
     (st->sample_aspect_ratio.num == 1 || st->sample_aspect_ratio.num == 0) &&
      st->codecpar->sample_aspect_ratio.num != 0)
  {
    forced = false;
    return av_q2d(st->codecpar->sample_aspect_ratio);
  }

  if (st->sample_aspect_ratio.num != 0)
  {
    forced = true;
    return av_q2d(st->sample_aspect_ratio);
  }

  forced = false;
  return 0.0;
}

void CDVDDemuxFFmpeg::CreateStreams(unsigned int program)
{
  // changes must keep increasing across rebuilds; consumers detect a rebuild by comparing values
  std::map<int, int> prevChanges;
  for (const auto& [streamIdx, stream] : m_streams)
    prevChanges[streamIdx] = stream->changes;

  // only carries on the rebuild path; on Open() m_streams is empty and there is nothing to carry
  const auto addStreamKeepingChanges = [this, &prevChanges](int streamIdx)
  {
    CDemuxStream* stream = AddStream(streamIdx);
    if (!stream)
      return;

    if (const auto it = prevChanges.find(streamIdx); it != prevChanges.end())
      stream->changes = it->second + 1;
  };

  DisposeStreams();

  // add the ffmpeg streams to our own stream map
  if (m_pFormatContext->nb_programs)
  {
    // check if desired program is available
    if (program < m_pFormatContext->nb_programs)
    {
      m_program = program;
      m_streamsInProgram = m_pFormatContext->programs[program]->nb_stream_indexes;
      m_pFormatContext->programs[program]->discard = AVDISCARD_NONE;
    }
    else
      m_program = UINT_MAX;

    // look for first non empty stream and discard nonselected programs
    for (unsigned int i = 0; i < m_pFormatContext->nb_programs; i++)
    {
      if (m_program == UINT_MAX && m_pFormatContext->programs[i]->nb_stream_indexes > 0)
      {
        m_program = i;
      }

      if (i != m_program)
        m_pFormatContext->programs[i]->discard = AVDISCARD_ALL;
    }
    if (m_program != UINT_MAX)
    {
      m_pFormatContext->programs[m_program]->discard = AVDISCARD_NONE;
#ifdef HAVE_DVBRIDGE
      FindDVLayers();
#endif

      // add streams from selected program
      for (unsigned int i = 0; i < m_pFormatContext->programs[m_program]->nb_stream_indexes; i++)
      {
        int streamIdx = m_pFormatContext->programs[m_program]->stream_index[i];
        m_pFormatContext->streams[streamIdx]->discard = AVDISCARD_NONE;
        addStreamKeepingChanges(streamIdx);
      }

      // discard all unneeded streams
      for (unsigned int i = 0; i < m_pFormatContext->nb_streams; i++)
      {
        m_pFormatContext->streams[i]->discard = AVDISCARD_NONE;
        if (GetStream(i) == nullptr)
          m_pFormatContext->streams[i]->discard = AVDISCARD_ALL;
      }
    }
  }
  else
    m_program = UINT_MAX;

  // if there were no programs or they were all empty, add all streams
  if (m_program == UINT_MAX)
  {
#ifdef HAVE_DVBRIDGE
    FindDVLayers();
#endif
    for (unsigned int i = 0; i < m_pFormatContext->nb_streams; i++)
      addStreamKeepingChanges(static_cast<int>(i));
  }
#ifdef HAVE_DVBRIDGE
  KeepDVLayers();
#endif
}

void CDVDDemuxFFmpeg::SaveProbedStreamParameters()
{
  ClearProbedStreamParameters();

  if (!m_pFormatContext)
    return;

  for (unsigned int i = 0; i < m_pFormatContext->nb_streams; i++)
  {
    const AVStream* st = m_pFormatContext->streams[i];
    if (!st || !st->codecpar)
      continue;

    ProbedStream probed;
    probed.codecpar.reset(avcodec_parameters_alloc());
    if (!probed.codecpar)
      continue;

    if (avcodec_parameters_copy(probed.codecpar.get(), st->codecpar) < 0)
      continue;

    probed.rFrameRate = st->r_frame_rate;
    probed.avgFrameRate = st->avg_frame_rate;
    probed.sampleAspectRatio = st->sample_aspect_ratio;
    m_probedStreams[static_cast<int>(i)] = std::move(probed);
  }
}

void CDVDDemuxFFmpeg::RestoreProbedStreamParameters()
{
  if (m_probedStreams.empty() || !m_pFormatContext)
    return;

  unsigned int restored = 0;

  for (unsigned int i = 0; i < m_pFormatContext->nb_streams; i++)
  {
    const auto it = m_probedStreams.find(static_cast<int>(i));
    if (it == m_probedStreams.end())
      continue;

    AVStream* st = m_pFormatContext->streams[i];
    const AVCodecParameters* probed = it->second.codecpar.get();
    if (!st || !st->codecpar || !probed)
      continue;

    if (st->codecpar->codec_type != probed->codec_type ||
        st->codecpar->codec_id != probed->codec_id)
    {
      CLog::LogF(LOGDEBUG, "stream {} changed across the re-open, keeping the current parameters",
                 i);
      continue;
    }

    if (probed->codec_type == AVMEDIA_TYPE_VIDEO && (probed->width == 0 || probed->height == 0))
    {
      CLog::LogF(LOGDEBUG, "stream {} was not fully probed, leaving it to the demuxer", i);
      continue;
    }

    // Only fill in what the re-open does not know, and never extradata or ch_layout:
    // ResetVideoStreams() clears extradata so that TransportStreamVideoState() waits for the
    // demuxer to find it again, which is what starts playback on an i-frame; a restored ch_layout
    // outlives the channel count the demuxer resets from the PMT, which IsProgramChange() then
    // reads as a change and rebuilds the streams for nothing.
    AVCodecParameters* cur = st->codecpar;

    if (cur->profile == AV_PROFILE_UNKNOWN)
      cur->profile = probed->profile;
    if (cur->level == AV_LEVEL_UNKNOWN)
      cur->level = probed->level;
    if (cur->format < 0) // AV_PIX_FMT_NONE / AV_SAMPLE_FMT_NONE
      cur->format = probed->format;
    if (cur->bit_rate == 0)
      cur->bit_rate = probed->bit_rate;
    if (cur->bits_per_coded_sample == 0)
      cur->bits_per_coded_sample = probed->bits_per_coded_sample;
    if (cur->bits_per_raw_sample == 0)
      cur->bits_per_raw_sample = probed->bits_per_raw_sample;

    if (cur->codec_type == AVMEDIA_TYPE_VIDEO)
    {
      if (cur->width == 0 || cur->height == 0)
      {
        cur->width = probed->width;
        cur->height = probed->height;
      }
      if (cur->sample_aspect_ratio.num == 0)
        cur->sample_aspect_ratio = probed->sample_aspect_ratio;
      if (cur->field_order == AV_FIELD_UNKNOWN)
        cur->field_order = probed->field_order;
      if (cur->color_range == AVCOL_RANGE_UNSPECIFIED)
        cur->color_range = probed->color_range;
      if (cur->color_primaries == AVCOL_PRI_UNSPECIFIED)
        cur->color_primaries = probed->color_primaries;
      if (cur->color_trc == AVCOL_TRC_UNSPECIFIED)
        cur->color_trc = probed->color_trc;
      if (cur->color_space == AVCOL_SPC_UNSPECIFIED)
        cur->color_space = probed->color_space;
      if (cur->chroma_location == AVCHROMA_LOC_UNSPECIFIED)
        cur->chroma_location = probed->chroma_location;
      // Hades: the rate that the header of a VC-1, H.264 or MPEG-2 stream declares: only the
      // analysis fills it in, and AddStream() needs it to tell FFmpeg's field rate from the stream's
      // own (BlurayVc1Rate.h)
      if (KODI::BLURAYVC1::DeclaredRateKept(FieldRateCodecOf(cur->codec_id)) &&
          (cur->framerate.num == 0 || cur->framerate.den == 0))
        cur->framerate = probed->framerate;

      if (st->r_frame_rate.num == 0 || st->r_frame_rate.den == 0)
        st->r_frame_rate = it->second.rFrameRate;
      if (st->avg_frame_rate.num == 0 || st->avg_frame_rate.den == 0)
        st->avg_frame_rate = it->second.avgFrameRate;
      if (st->sample_aspect_ratio.num == 0)
        st->sample_aspect_ratio = it->second.sampleAspectRatio;
    }
    else if (cur->codec_type == AVMEDIA_TYPE_AUDIO)
    {
      if (cur->sample_rate == 0)
        cur->sample_rate = probed->sample_rate;
      if (cur->block_align == 0)
        cur->block_align = probed->block_align;
      if (cur->frame_size == 0)
        cur->frame_size = probed->frame_size;
    }

    restored++;
  }

  CLog::LogF(LOGDEBUG, "restored the probed parameters of {} of {} streams after the re-open",
             restored, m_probedStreams.size());
}

void CDVDDemuxFFmpeg::ClearProbedStreamParameters()
{
  m_probedStreams.clear();
}

void CDVDDemuxFFmpeg::DisposeStreams()
{
  std::map<int, CDemuxStream*>::iterator it;
  for(it = m_streams.begin(); it != m_streams.end(); ++it)
    delete it->second;
  m_streams.clear();
  m_parsers.clear();
  ResetOffsetMetadata();
  // (Hades: a search through the packets of a stream ends with it)
  m_inBandSearch.reset();
  m_inBandStream = -1;
}

CDemuxStream* CDVDDemuxFFmpeg::AddStream(int streamIdx)
{
  AVStream* pStream = m_pFormatContext->streams[streamIdx];
#ifdef HAVE_DVBRIDGE
  // The enhancement layer of a Dolby Vision stream in two tracks is no stream of its own for the
  // player: it is joined to the base layer while reading (see ReadFrame()).
  if (streamIdx == m_dvEnhancementIndex)
    return nullptr;
#endif
  if (pStream && pStream->discard != AVDISCARD_ALL)
  {
    // Video (mp4) from GoPro cameras can have a 'meta' track used for a file repair containing
    // 'fdsc' data, this is also called the SOS track.
    if (pStream->codecpar->codec_tag == MKTAG('f','d','s','c'))
    {
      CLog::Log(LOGDEBUG, "CDVDDemuxFFmpeg::AddStream - discarding fdsc stream");
      pStream->discard = AVDISCARD_ALL;
      return nullptr;
    }

    // FFmpeg adds the image attachments as video streams
    if ((pStream->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0)
    {
      CLog::LogF(LOGDEBUG, "discarding image attachment");
      pStream->discard = AVDISCARD_ALL;
      return nullptr;
    }

    CDemuxStream* stream = nullptr;

    switch (pStream->codecpar->codec_type)
    {
      case AVMEDIA_TYPE_AUDIO:
      {
        CDemuxStreamAudioFFmpeg* st = new CDemuxStreamAudioFFmpeg(pStream);
        stream = st;
        int codecparChannels = pStream->codecpar->ch_layout.nb_channels;
        // (Hades: not the mask of a layout that has none, nor only its first 32 bits)
        const uint64_t codecparChannelLayout =
            CAEUtil::GetAVLayoutMask(pStream->codecpar->ch_layout);
        st->iChannels = codecparChannels;
        st->iChannelLayout = codecparChannelLayout;
        st->iSampleRate = pStream->codecpar->sample_rate;
        st->iBlockAlign = pStream->codecpar->block_align;

        // Read bitrate from BPS tag for MKVs missing bitrate info in stream header
        if (pStream->codecpar->bit_rate == 0 && av_dict_get(pStream->metadata, "BPS", NULL, 0))
        {
          st->iBitRate = static_cast<int>(
              strtol(av_dict_get(pStream->metadata, "BPS", NULL, 0)->value, NULL, 10));
        }
        else
        {
          st->iBitRate = static_cast<int>(pStream->codecpar->bit_rate);
        }
        st->iBitsPerSample = pStream->codecpar->bits_per_raw_sample;
        char buf[32] = {};
        // https://github.com/FFmpeg/FFmpeg/blob/6ccc3989d15/doc/APIchanges#L50-L53
        av_channel_layout_describe(&pStream->codecpar->ch_layout, buf, sizeof(buf));
        st->m_channelLayoutName = buf;
        if (st->iBitsPerSample == 0)
          st->iBitsPerSample = pStream->codecpar->bits_per_coded_sample;

        if (av_dict_get(pStream->metadata, "title", NULL, 0))
          st->m_description = av_dict_get(pStream->metadata, "title", NULL, 0)->value;

        break;
      }
      case AVMEDIA_TYPE_VIDEO:
      {
        CDemuxStreamVideoFFmpeg* st = new CDemuxStreamVideoFFmpeg(pStream);
        stream = st;
        if (strcmp(m_pFormatContext->iformat->name, "flv") == 0)
          st->bVFR = true;
        else
          st->bVFR = false;

        // never trust pts in avi files with h264.
        if (m_bAVI && pStream->codecpar->codec_id == AV_CODEC_ID_H264)
          st->bPTSInvalid = true;

        AVRational frameRate = av_guess_frame_rate(m_pFormatContext, pStream, nullptr);

        // av_guess_frame_rate prefers r_frame_rate, which is the peak rate for VFR
        // content; average fps is more accurate where the container provides it
        if (m_bMatroska && pStream->avg_frame_rate.num > 0 && pStream->avg_frame_rate.den > 0)
          frameRate = pStream->avg_frame_rate;

        // Hades: a VC-1 stream whose rate FFmpeg gives as its field rate, because its analysis stopped
        // before the third picture or, in a file opened again, its codec context has not read the
        // header yet (BlurayVc1Rate.h): the rate its sequence header declares, where the disc's
        // playlist declares it too, or, in a file of MPEG-TS (a .m2ts of a disc, a .ts), by itself;
        // and the same for an interlaced H.264 or MPEG-2 stream of a file of MPEG-TS, whose field
        // rate VideoPlayer would double for the mode (100 Hz for 1080i25)
        const KODI::BLURAYVC1::Codec fieldRateCodec = FieldRateCodecOf(pStream->codecpar->codec_id);
        bool disc = false;
#ifdef HAVE_LIBBLURAY
        disc = m_pInput->IsStreamType(DVDSTREAM_TYPE_BLURAY);
#endif
        const bool transportStream = KODI::BLURAYVC1::IsTransportStream(
            m_pFormatContext->iformat ? m_pFormatContext->iformat->name : nullptr);
        const AVFieldOrder fieldOrder = pStream->codecpar->field_order;
        if (KODI::BLURAYVC1::Looked(fieldRateCodec, disc, transportStream,
                                    fieldOrder == AV_FIELD_TT || fieldOrder == AV_FIELD_BB ||
                                        fieldOrder == AV_FIELD_TB || fieldOrder == AV_FIELD_BT))
        {
          const AVRational declared = pStream->codecpar->framerate;
          KODI::BLURAYVC1::Rate stated;
          const char* by = nullptr;
#ifdef HAVE_LIBBLURAY
          if (disc)
          {
            const auto bluray = std::static_pointer_cast<CDVDInputStreamBluray>(m_pInput);
            if (bluray->GetVideoStreamRate(pStream->id, stated.num, stated.den))
              by = "its sequence header and the disc's playlist declare";
          }
#endif
          if (!disc && transportStream)
          {
            stated = {declared.num, declared.den};
            by = fieldRateCodec == KODI::BLURAYVC1::Codec::H264
                     ? "its sequence parameter set declares"
                     : "its sequence header declares";
          }
          if (by && KODI::BLURAYVC1::IsFieldRate(
                        {frameRate.num, frameRate.den},
                        {pStream->avg_frame_rate.num, pStream->avg_frame_rate.den},
                        {declared.num, declared.den}, stated))
          {
            CLog::Log(
                LOGINFO,
                "CDVDDemuxFFmpeg::AddStream - stream {}: {} at {}/{} from FFmpeg, twice the "
                "{}/{} that {} ({}): {}/{} is taken",
                pStream->index,
                fieldRateCodec == KODI::BLURAYVC1::Codec::VC1    ? "VC-1"
                : fieldRateCodec == KODI::BLURAYVC1::Codec::H264 ? "H.264"
                                                                 : "MPEG-2",
                frameRate.num, frameRate.den, stated.num, stated.den, by,
                pStream->avg_frame_rate.num > 0 && pStream->avg_frame_rate.den > 0
                    ? "FFmpeg has not read the header again since the file was opened again"
                    : "FFmpeg's analysis ended before it had the average rate",
                declared.num, declared.den);
            frameRate = declared;
          }
        }

        if (frameRate.num > 0 && frameRate.den > 0)
        {
          st->iFpsRate = frameRate.num;
          st->iFpsScale = frameRate.den;
        }

        st->interlaced = pStream->codecpar->field_order == AV_FIELD_TT ||
                         pStream->codecpar->field_order == AV_FIELD_BB ||
                         pStream->codecpar->field_order == AV_FIELD_TB ||
                         pStream->codecpar->field_order == AV_FIELD_BT;

        // Statistics can disambiguate whole-ms DefaultDuration values such as
        // 42ms (23.976 or 24 fps). This is an initial rate estimate, not a CFR test;
        // bVFR does not identify variable-rate Matroska streams here.
        if (m_bMatroska && pStream->codecpar->field_order == AV_FIELD_PROGRESSIVE)
        {
          const AVDictionaryEntry* statFrames =
              av_dict_get(pStream->metadata, "NUMBER_OF_FRAMES", nullptr, AV_DICT_IGNORE_SUFFIX);
          const AVDictionaryEntry* statDuration =
              av_dict_get(pStream->metadata, "DURATION", nullptr, AV_DICT_IGNORE_SUFFIX);
          if (statFrames && statDuration)
          {
            const double statsFps =
                CDVDDemuxUtils::FrameRateFromStatistics(statFrames->value, statDuration->value);
            const int declaredRate = st->iFpsRate;
            const int declaredScale = st->iFpsScale;
            if (CDVDDemuxUtils::SnapMsQuantisedFrameRate(st->iFpsRate, st->iFpsScale, statsFps))
              CLog::Log(LOGINFO,
                        "CDVDDemuxFFmpeg::AddStream - stream {}: correcting ms-quantised fps "
                        "{}/{} to {}/{} (statistics fps: {:.3f})",
                        pStream->index, declaredRate, declaredScale, st->iFpsRate, st->iFpsScale,
                        statsFps);
          }
        }

        st->iWidth = pStream->codecpar->width;
        st->iHeight = pStream->codecpar->height;
        // Hades: the part of the picture that the file says is shown (ContainerCrop.h: Matroska's
        // PixelCrop), and the display aspect ratio of that part
        if (const AVPacketSideData* cropping{av_packet_side_data_get(
                pStream->codecpar->coded_side_data, pStream->codecpar->nb_coded_side_data,
                AV_PKT_DATA_FRAME_CROPPING)})
        {
          st->crop = KODI::CONTAINER_CROP::FromSideData(cropping->data, cropping->size, st->iWidth,
                                                        st->iHeight);
          CLog::Log(LOGINFO,
                    "CDVDDemuxFFmpeg::AddStream - stream {}: the file shows a part of the "
                    "picture: {}",
                    pStream->index,
                    st->crop.Any()
                        ? fmt::format("{}x{} of {}x{} (left {}, top {}, right {}, bottom {})",
                                      KODI::CONTAINER_CROP::ShownWidth(st->crop, st->iWidth),
                                      KODI::CONTAINER_CROP::ShownHeight(st->crop, st->iHeight),
                                      st->iWidth, st->iHeight, st->crop.left, st->crop.top,
                                      st->crop.right, st->crop.bottom)
                        : std::string("not taken: it leaves no picture of the stream's size"));
        }
        st->fAspect = SelectAspect(pStream, st->bForcedAspect);
        // Hades: a Matroska file that gives the part it shows the display size of the whole
        // picture (ContainerCrop.h: DisplaySizeOfTheWhole()): the pixels of the codec, else square
        // ones, so that the part keeps its own shape. Not in 3D, whose display size is of the eyes.
        if (m_bMatroska && st->crop.Any() &&
            !av_dict_get(pStream->metadata, "stereo_mode", nullptr, 0) &&
            KODI::CONTAINER_CROP::DisplaySizeOfTheWhole(st->crop, st->iWidth, st->iHeight,
                                                        pStream->sample_aspect_ratio.num,
                                                        pStream->sample_aspect_ratio.den))
        {
          const AVRational codec{pStream->codecpar->sample_aspect_ratio};
          st->fAspect = codec.num > 0 && codec.den > 0 &&
                                av_cmp_q(codec, pStream->sample_aspect_ratio) != 0
                            ? av_q2d(codec)
                            : 1.0;
          CLog::Log(LOGINFO,
                    "CDVDDemuxFFmpeg::AddStream - stream {}: the file gives the part it shows the "
                    "display size of the whole picture ({}:{} pixels would stretch it to {}x{}): "
                    "pixels of {:.4f} taken",
                    pStream->index, pStream->sample_aspect_ratio.num,
                    pStream->sample_aspect_ratio.den, st->iWidth, st->iHeight, st->fAspect);
        }
        if (pStream->codecpar->height)
          st->fAspect *=
              static_cast<double>(KODI::CONTAINER_CROP::ShownWidth(st->crop, st->iWidth)) /
              KODI::CONTAINER_CROP::ShownHeight(st->crop, st->iHeight);
        st->iOrientation = 0;
        st->iBitsPerPixel = pStream->codecpar->bits_per_coded_sample;

        // Read bitrate from BPS tag for MKVs missing bitrate info in stream header
        if (pStream->codecpar->bit_rate == 0 && av_dict_get(pStream->metadata, "BPS", NULL, 0))
        {
          st->iBitRate = static_cast<int>(
              strtol(av_dict_get(pStream->metadata, "BPS", NULL, 0)->value, NULL, 10));
        }
        else
        {
          st->iBitRate = static_cast<int>(pStream->codecpar->bit_rate);
        }
        st->bitDepth = 8;
        const AVPixFmtDescriptor* desc =
            av_pix_fmt_desc_get(static_cast<AVPixelFormat>(pStream->codecpar->format));
        if (desc != nullptr)
          st->bitDepth = desc->comp[0].depth;

        // Hades: the colour that its decoder will give its pictures, where the container said
        // another (TakeDecoderColour())
        TakeDecoderColour(pStream);
        // Hades: a PQ or HLG stream that does not say its primaries or its matrix (InferHdrColour())
        if (KODI::UTILS::InferHdrColour(pStream->codecpar->color_trc,
                                        pStream->codecpar->color_primaries,
                                        pStream->codecpar->color_space))
          CLog::Log(LOGINFO,
                    "CDVDDemuxFFmpeg: stream {}: {} without its primaries or its matrix: taken as "
                    "ITU-R BT.2100 has it (primaries {}, matrix {})",
                    pStream->index,
                    pStream->codecpar->color_trc == AVCOL_TRC_SMPTE2084 ? "PQ" : "HLG",
                    av_color_primaries_name(pStream->codecpar->color_primaries),
                    av_color_space_name(pStream->codecpar->color_space));
        st->colorPrimaries = pStream->codecpar->color_primaries;
        st->colorSpace = pStream->codecpar->color_space;
        st->colorTransferCharacteristic = pStream->codecpar->color_trc;
        st->colorRange = pStream->codecpar->color_range;
        st->hdr_type = DetermineHdrType(pStream);

        // https://github.com/FFmpeg/FFmpeg/blob/release/7.0/doc/APIchanges
        const AVPacketSideData* sideData = nullptr;

        if (st->hdr_type == StreamHdrType::HDR_TYPE_DOLBYVISION)
        {

          sideData =
              av_packet_side_data_get(pStream->codecpar->coded_side_data,
                                      pStream->codecpar->nb_coded_side_data, AV_PKT_DATA_DOVI_CONF);
          if (sideData && sideData->size >= sizeof(AVDOVIDecoderConfigurationRecord))
          {
            st->dovi = *reinterpret_cast<const AVDOVIDecoderConfigurationRecord*>(sideData->data);
          }
#ifdef HAVE_DVBRIDGE
          sideData = av_packet_side_data_get(pStream->codecpar->coded_side_data,
                                            pStream->codecpar->nb_coded_side_data, AV_PKT_DATA_HEVC_CONF);
          if (sideData && sideData->size >= 23 && sideData->size <= 1024 * 1024)
            st->doviELConfig = FFmpegExtraData(sideData->data, sideData->size);
#endif
        }
#ifdef HAVE_DVBRIDGE
        // made Dolby Vision by its RPUs (ProbeDolbyVision()), and made again
        if (const auto promoted = m_dvPromoted.find(streamIdx); promoted != m_dvPromoted.end())
        {
          st->hdr_type = StreamHdrType::HDR_TYPE_DOLBYVISION;
          st->dovi = promoted->second;
          st->doviFromHdr10Plus = m_dvFromHdr10Plus.count(streamIdx) != 0;
          st->doviMeasured = m_dvMeasured.count(streamIdx) != 0;
          st->doviFromHlg = m_dvMeasuredHlg.count(streamIdx) != 0;
        }
        // (an unverified pair is no Dolby Vision stream until its packets show it: CheckDVLayers())
        if (streamIdx == m_dvBaseIndex && m_dvVerified)
        {
          // The base layer of a Dolby Vision stream in two tracks carries no Dolby Vision record
          // of its own. For the player it is the stream of the one-track form that ReadFrame()
          // makes of the two tracks.
          st->hdr_type = StreamHdrType::HDR_TYPE_DOLBYVISION;
          st->dovi = m_dvRecord;
          // In MP4 and Matroska the parameter sets of the enhancement layer are in the hvcC record
          // of its track, and may be nowhere else ('dvh1'): its decoder takes that record, as it
          // takes the one of the enhancement layer of a one-track MP4 file. A transport stream has
          // them in the stream and no record.
          // (Hades: none for a pair of RPUs alone, which has no enhancement layer)
          const AVCodecParameters* layer =
              m_pFormatContext->streams[m_dvEnhancementIndex]->codecpar;
          if (m_dvRecord.el_present_flag &&
              CDVLayerMerge::IsConfigurationRecord(layer->extradata, layer->extradata_size))
            st->doviELConfig = FFmpegExtraData(layer->extradata, layer->extradata_size);
        }
#endif

        sideData = av_packet_side_data_get(pStream->codecpar->coded_side_data,
                                           pStream->codecpar->nb_coded_side_data,
                                           AV_PKT_DATA_MASTERING_DISPLAY_METADATA);
        if (sideData && sideData->size)
        {
          st->masteringMetaData = std::make_shared<AVMasteringDisplayMetadata>(
              *reinterpret_cast<const AVMasteringDisplayMetadata*>(sideData->data));
        }

        sideData = av_packet_side_data_get(pStream->codecpar->coded_side_data,
                                           pStream->codecpar->nb_coded_side_data,
                                           AV_PKT_DATA_CONTENT_LIGHT_LEVEL);
        if (sideData && sideData->size)
        {
          st->contentLightMetaData = std::make_shared<AVContentLightMetadata>(
              *reinterpret_cast<const AVContentLightMetadata*>(sideData->data));
        }

        sideData = av_packet_side_data_get(pStream->codecpar->coded_side_data,
                                           pStream->codecpar->nb_coded_side_data,
                                           AV_PKT_DATA_DISPLAYMATRIX);
        if (sideData)
        {
          const double theta =
              av_display_rotation_get(reinterpret_cast<const int32_t*>(sideData->data));
          if (!std::isnan(theta))
          {
            st->iOrientation = ((static_cast<int>(-theta) % 360) + 360) % 360;
          }
        }

        // detect stereoscopic mode
        std::string stereoMode = GetStereoModeFromMetadata(pStream->metadata);
          // check for metadata in file if detection in stream failed
        if (stereoMode.empty())
          stereoMode = GetStereoModeFromMetadata(m_pFormatContext->metadata);
        if (!stereoMode.empty())
          st->stereo_mode = stereoMode;

        // Hades: a track whose two eyes are coded as two views (H.264 MVC, MV-HEVC) is announced as
        // what its decoder gives (ChooseTwoViews())
        ChooseTwoViews(pStream, st, false);

        if (m_pInput->IsStreamType(DVDSTREAM_TYPE_DVD))
        {
          if (pStream->codecpar->codec_id == AV_CODEC_ID_PROBE)
          {
            // fix MPEG-1/MPEG-2 video stream probe returning AV_CODEC_ID_PROBE for still frames.
            // ffmpeg issue 1871, regression from ffmpeg r22831.
            if ((pStream->id & 0xF0) == 0xE0)
            {
              pStream->codecpar->codec_id = AV_CODEC_ID_MPEG2VIDEO;
              pStream->codecpar->codec_tag = MKTAG('M','P','2','V');
              CLog::Log(LOGERROR, "{} - AV_CODEC_ID_PROBE detected, forcing AV_CODEC_ID_MPEG2VIDEO",
                        __FUNCTION__);
            }
          }
        }
        if (av_dict_get(pStream->metadata, "title", NULL, 0))
          st->m_description = av_dict_get(pStream->metadata, "title", NULL, 0)->value;

        break;
      }
      case AVMEDIA_TYPE_DATA:
      {
        if (pStream->codecpar->codec_tag == MKTAG('w', 'v', 't', 't'))
        {
          // WebVTT ISOBMFF format
          CDemuxStreamSubtitleFFmpeg* st = new CDemuxStreamSubtitleFFmpeg(pStream);
          if (av_dict_get(pStream->metadata, "title", nullptr, 0))
            st->m_description = av_dict_get(pStream->metadata, "title", nullptr, 0)->value;

          stream = st;

          // To use COverlayCodecWebVTT decoder set codec id and extradata
          pStream->codecpar->codec_id = AV_CODEC_ID_WEBVTT;
          stream->extraData = FFmpegExtraData(reinterpret_cast<const uint8_t*>("fmp4"), 4);
        }
        else
        {
          stream = new CDemuxStream();
          stream->type = StreamType::DATA;
        }
        break;
      }
      case AVMEDIA_TYPE_SUBTITLE:
      {
        if (pStream->codecpar->codec_id == AV_CODEC_ID_DVB_TELETEXT && CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(CSettings::SETTING_VIDEOPLAYER_TELETEXTENABLED))
        {
          CDemuxStreamTeletext* st = new CDemuxStreamTeletext();
          stream = st;
          stream->type = StreamType::TELETEXT;
          break;
        }
        else
        {
          CDemuxStreamSubtitleFFmpeg* st = new CDemuxStreamSubtitleFFmpeg(pStream);
          stream = st;

          if (pStream->codecpar->codec_id == AV_CODEC_ID_WEBVTT)
          {
            stream->flags = static_cast<StreamFlags>(static_cast<int>(stream->flags) |
                                                     FLAG_WEBVTT_DATA_PACKETS);
          }

          if (av_dict_get(pStream->metadata, "title", NULL, 0))
            st->m_description = av_dict_get(pStream->metadata, "title", NULL, 0)->value;

          // matroska tags carry their language as a key suffix: "3d-plane-eng"
          if (const AVDictionaryEntry* plane =
                  av_dict_get(pStream->metadata, "3d-plane", nullptr, AV_DICT_IGNORE_SUFFIX))
            st->m_offsetSequence = KODI::VIDEO::BLURAY::ParseOffsetSequenceTag(plane->value);
          break;
        }
      }
      case AVMEDIA_TYPE_ATTACHMENT:
      {
        // MKV attachments. Only bothering with fonts for now.
        AVDictionaryEntry* attachmentMimetype =
            av_dict_get(pStream->metadata, "mimetype", nullptr, 0);

        if (pStream->codecpar->codec_id == AV_CODEC_ID_TTF ||
            pStream->codecpar->codec_id == AV_CODEC_ID_OTF || AttachmentIsFont(attachmentMimetype))
        {
          // Temporary fonts are extracted to the temporary fonts path
          //! @todo: temporary font file management should be completely
          //! removed, by sending font data to the subtitle renderer and
          //! using libass ass_add_font to add the fonts directly in memory.
          std::string filePath{KODI::UTILS::FONT::FONTPATH::TEMP};
          XFILE::CDirectory::Create(filePath);

          AVDictionaryEntry* nameTag = av_dict_get(pStream->metadata, "filename", NULL, 0);
          if (nameTag)
          {
            filePath += CUtil::MakeLegalFileName(nameTag->value, LegalPath::WIN32_COMPAT);
            XFILE::CFile file;
            if (pStream->codecpar->extradata && file.OpenForWrite(filePath))
            {
              if (file.Write(pStream->codecpar->extradata, pStream->codecpar->extradata_size) !=
                  pStream->codecpar->extradata_size)
              {
                file.Close();
                XFILE::CFile::Delete(filePath);
                CLog::LogF(LOGDEBUG, "Error saving font file \"{}\"", filePath);
              }
            }
          }
          else
          {
            CLog::LogF(LOGERROR, "Attached font has no name");
          }
        }
        stream = new CDemuxStream();
        stream->type = StreamType::NONE;
        break;
      }
      default:
      {
        // if analyzing streams is skipped, unknown streams may become valid later
        if (m_streaminfo && IsTransportStreamReady())
        {
          CLog::LogF(LOGDEBUG, "Discarding unknown stream with id: {}", pStream->index);
          pStream->discard = AVDISCARD_ALL;
          return nullptr;
        }
        stream = new CDemuxStream();
        stream->type = StreamType::NONE;
      }
    }

    // generic stuff
    if (pStream->duration != (int64_t)AV_NOPTS_VALUE)
      stream->iDuration = (int)((pStream->duration / AV_TIME_BASE) & 0xFFFFFFFF);

    stream->codec = pStream->codecpar->codec_id;
    stream->codec_fourcc = pStream->codecpar->codec_tag;
    stream->profile = pStream->codecpar->profile;
    stream->level = pStream->codecpar->level;

    stream->source = STREAM_SOURCE_DEMUX;
    stream->pPrivate = pStream;
    stream->flags =
        static_cast<StreamFlags>(static_cast<int>(stream->flags) | pStream->disposition);

    AVDictionaryEntry* langTag = av_dict_get(pStream->metadata, "language", NULL, 0);
    if (!langTag)
    {
      // only for avi audio streams
      if ((strcmp(m_pFormatContext->iformat->name, "avi") == 0) && (pStream->codecpar->codec_type == AVMEDIA_TYPE_AUDIO))
      {
        // only defined for streams 1 to 9
        if ((streamIdx > 0) && (streamIdx < 10))
        {
          // search for language information in RIFF-Header ("IAS1": first language - "IAS9": ninth language)
          char riff_tag_string[5] = {'I', 'A', 'S', (char)(streamIdx + '0'), '\0'};
          langTag = av_dict_get(m_pFormatContext->metadata, riff_tag_string, NULL, 0);
          if (!langTag && (streamIdx == 1))
          {
            // search for language information in RIFF-Header ("ILNG": language)
            langTag = av_dict_get(m_pFormatContext->metadata, "language", NULL, 0);
          }
        }
      }
    }
    if (langTag)
    {
      // A transport stream can carry several ISO 639 language descriptors for one track, which
      // ffmpeg joins with commas ("deu,eng" for dual mono, or one entry per DVB subtitle page)
      const std::string_view language{langTag->value};
      stream->language = CLanguageTag::Parse(std::string{language.substr(0, language.find(','))});
      //! @todo ffmpeg does not read the Matroska v4 LanguageBCP47 element, which takes priority
      //! over Language when present, so every track is reported with the value of Language. The
      //! curly-brace tag in the title field is the interim way to state a track's real language.
      AVDictionaryEntry* title = av_dict_get(pStream->metadata, "title", NULL, 0);
      if (title && title->value)
      {
        if (const auto tag = CLanguageTag::FindInText(title->value); tag.has_value())
          stream->language = *tag;
      }
    }

    if (stream->type != StreamType::NONE && pStream->codecpar->extradata &&
        pStream->codecpar->extradata_size > 0)
    {
      stream->extraData =
          FFmpegExtraData(pStream->codecpar->extradata, pStream->codecpar->extradata_size);
    }

#ifdef HAVE_LIBBLURAY
    if (m_pInput->IsStreamType(DVDSTREAM_TYPE_BLURAY))
    {
      // UHD BD have a secondary video stream called by Dolby as enhancement layer.
      // This is not used by streaming services and devices (ATV, Nvidia Shield, XONE).
      if (pStream->id == 0x1015)
      {
        CLog::Log(LOGDEBUG, "CDVDDemuxFFmpeg::AddStream - discarding Dolby Vision stream");
        pStream->discard = AVDISCARD_ALL;
        delete stream;
        return nullptr;
      }

      // Menus are drawn by libbluray, which reads the interactive graphics stream itself. FFmpeg
      // has no codec for it and can probe it as audio that never decodes, stalling playback.
      if (HDMV_PID_IG_FIRST <= pStream->id && pStream->id <= HDMV_PID_IG_LAST)
      {
        CLog::Log(LOGDEBUG,
                  "CDVDDemuxFFmpeg::AddStream - discarding bluray interactive graphics stream "
                  "0x{:04x}",
                  pStream->id);
        pStream->discard = AVDISCARD_ALL;
        delete stream;
        return nullptr;
      }

      // A clip can carry streams that only another playlist sharing it presents, eg. the audio of
      // another cut of a seamless branching disc, which is wrong in the parts of this one
      const auto bluray{std::static_pointer_cast<CDVDInputStreamBluray>(m_pInput)};
      if (!bluray->IsPresentedStream(pStream->id))
      {
        CLog::Log(LOGDEBUG,
                  "CDVDDemuxFFmpeg::AddStream - discarding bluray stream 0x{:04x} not presented by "
                  "the playlist",
                  pStream->id);
        pStream->discard = AVDISCARD_ALL;
        delete stream;
        return nullptr;
      }
      stream->dvdNavId = pStream->id;

      // Hades: a stream is not a duplicate of itself. One that begins later than the film has no
      // channels nor sampling rate until its first packet, and is added again with them: it was
      // found here, and nothing more was read of it
      auto it = std::find_if(m_streams.begin(), m_streams.end(),
        [&stream, streamIdx](const std::pair<int, CDemuxStream*>& v)
        {return v.first != streamIdx && (v.second->dvdNavId == stream->dvdNavId) && (v.second->type == stream->type); });

      if (it != m_streams.end())
      {
        if (stream->codec == AV_CODEC_ID_AC3 && it->second->codec == AV_CODEC_ID_TRUEHD)
          CLog::Log(LOGDEBUG, "CDVDDemuxFFmpeg::AddStream - discarding duplicated bluray stream (truehd ac3 core)");
        else
          CLog::Log(LOGDEBUG, "CDVDDemuxFFmpeg::AddStream - discarding duplicate bluray stream {}",
                    stream->codecName);

        pStream->discard = AVDISCARD_ALL;
        delete stream;
        return nullptr;
      }
      // Hades: a picture-in-picture stream of the disc is never what the player opens by itself
      // (BluraySecondaryStreams.h); it stays one the user can choose
      if (KODI::BLURAYSTREAMS::IsSecondary(pStream->id))
        CLog::Log(LOGINFO,
                  "CDVDDemuxFFmpeg::AddStream - PID 0x{:x} is a picture-in-picture {} stream of "
                  "the disc: the player does not open it by itself, it can be chosen",
                  pStream->id, stream->type == StreamType::VIDEO ? "video" : "audio");
      std::string blurayLanguage;
      bluray->GetStreamInfo(pStream->id, blurayLanguage);
      stream->language = CLanguageTag::Parse(blurayLanguage);

      // The transport stream of a bluray carries no disposition, so the default audio and subtitle
      // streams have to be flagged from the clip information (see IsDefaultStream)
      if (bluray->IsDefaultStream(pStream->id))
        stream->flags =
            static_cast<StreamFlags>(static_cast<int>(stream->flags) | StreamFlags::FLAG_DEFAULT);
    }
#endif
    if (m_pInput->IsStreamType(DVDSTREAM_TYPE_DVD))
    {
      // this stuff is really only valid for dvd's.
      // this is so that the physicalid matches the
      // id's reported from libdvdnav
      switch (stream->codec)
      {
        case AV_CODEC_ID_AC3:
          stream->dvdNavId = pStream->id - 128;
          break;
        case AV_CODEC_ID_DTS:
          stream->dvdNavId = pStream->id - 136;
          break;
        case AV_CODEC_ID_MP2:
          stream->dvdNavId = pStream->id - 448;
          break;
        case AV_CODEC_ID_PCM_S16BE:
          stream->dvdNavId = pStream->id - 160;
          break;
        case AV_CODEC_ID_DVD_SUBTITLE:
          stream->dvdNavId = pStream->id - 0x20;
          break;
        default:
          stream->dvdNavId = pStream->id & 0x1f;
          break;
      }
    }

    stream->uniqueId = pStream->index;
    stream->demuxerId = GetDemuxerId();

    AddStream(stream->uniqueId, stream);
    return stream;
  }
  else
    return nullptr;
}

/**
 * @brief Adds or updates a demux stream based in ffmpeg id
 */
void CDVDDemuxFFmpeg::AddStream(int streamIdx, CDemuxStream* stream)
{
  std::pair<std::map<int, CDemuxStream*>::iterator, bool> res;

  res = m_streams.insert(std::make_pair(streamIdx, stream));
  if (res.second)
  {
    /* was new stream */
    stream->uniqueId = streamIdx;
  }
  else
  {
    // changes must keep increasing across replacements; consumers detect them by comparing values
    stream->changes = res.first->second->changes + 1;
    delete res.first->second;
    res.first->second = stream;
  }
  CLog::Log(LOGDEBUG, "CDVDDemuxFFmpeg::AddStream ID: {}", streamIdx);
}


std::string CDVDDemuxFFmpeg::GetFileName()
{
  if (m_pInput)
    return m_pInput->GetFileName();
  else
    return "";
}

void CDVDDemuxFFmpeg::UseEditionChapters(size_t index)
{
  std::vector<ChapterFFmpeg> chapters;
  for (const MKV_EDITIONS::ChapterMark& mark :
       MKV_EDITIONS::EditionChapters(m_mkvEditions, index, GetStreamLength()))
    chapters.push_back({std::chrono::milliseconds(mark.startMs),
                        std::chrono::milliseconds(mark.endMs), mark.name});
  m_chapters = std::move(chapters);
}

int CDVDDemuxFFmpeg::GetChapterCount()
{
  std::shared_ptr<CDVDInputStream::IChapter> ich = std::dynamic_pointer_cast<CDVDInputStream::IChapter>(m_pInput);
  if (ich)
    return ich->GetChapterCount();

  return m_chapters.size();
}

int CDVDDemuxFFmpeg::GetChapter()
{
  std::shared_ptr<CDVDInputStream::IChapter> ich = std::dynamic_pointer_cast<CDVDInputStream::IChapter>(m_pInput);
  if (ich)
    return ich->GetChapter();

  if (m_chapters.empty() || m_currentPts == DVD_NOPTS_VALUE)
    return 0;

  const auto currentPts = std::chrono::milliseconds(DVD_TIME_TO_MSEC(m_currentPts));
  const std::size_t end = m_chapters.size() - 1;

  for (std::size_t i = 0; i < end; ++i)
  {
    if (currentPts >= m_chapters[i].m_startPts && currentPts < m_chapters[i + 1].m_startPts)
      return i + 1;
  }
  if (currentPts >= m_chapters[end].m_startPts)
    return static_cast<int>(end + 1);

  return 0;
}

void CDVDDemuxFFmpeg::GetChapterName(std::string& strChapterName, int chapterIdx)
{
  if (chapterIdx <= 0 || chapterIdx > GetChapterCount())
    chapterIdx = GetChapter();
  std::shared_ptr<CDVDInputStream::IChapter> ich = std::dynamic_pointer_cast<CDVDInputStream::IChapter>(m_pInput);
  if (ich)
    ich->GetChapterName(strChapterName, chapterIdx);
  else
  {
    if (chapterIdx <= 0)
      return;

    strChapterName = m_chapters[chapterIdx - 1].m_name;
  }
}

std::chrono::milliseconds CDVDDemuxFFmpeg::GetChapterPos(int chapterIdx)
{
  using namespace std::chrono_literals;

  if (chapterIdx <= 0 || chapterIdx > GetChapterCount())
    chapterIdx = GetChapter();
  if (chapterIdx <= 0)
    return 0ms;

  std::shared_ptr<CDVDInputStream::IChapter> ich = std::dynamic_pointer_cast<CDVDInputStream::IChapter>(m_pInput);
  if (ich)
    return ich->GetChapterPos(chapterIdx);

  return m_chapters[chapterIdx - 1].m_startPts;
}

bool CDVDDemuxFFmpeg::SeekChapter(int chapter, double* startpts)
{
  if (chapter < 1)
    chapter = 1;

  std::shared_ptr<CDVDInputStream::IChapter> ich = std::dynamic_pointer_cast<CDVDInputStream::IChapter>(m_pInput);
  if (ich)
  {
    CLog::Log(LOGDEBUG, "{} - chapter seeking using input stream", __FUNCTION__);
    if (!ich->SeekChapter(chapter))
      return false;

    if (startpts)
    {
      *startpts =
          DVD_SEC_TO_TIME(std::chrono::duration<double>(ich->GetChapterPos(chapter)).count());
    }

    FlushInputSeek();
    return true;
  }

  if (chapter < 1 || m_chapters.empty() || chapter > static_cast<int>(m_chapters.size()))
    return false;

  return SeekTime(
      std::chrono::duration_cast<std::chrono::milliseconds>(m_chapters[chapter - 1].m_startPts)
          .count(),
      true, startpts);
}

std::string CDVDDemuxFFmpeg::GetStreamCodecName(int iStreamId)
{
  CDemuxStream* stream = GetStream(iStreamId);
  if (stream)
  {
    return StreamUtils::GetCodecName(stream->codec, stream->profile);
  }
  return {};
}

bool CDVDDemuxFFmpeg::IsProgramChange()
{
  if (m_program == UINT_MAX)
    return false;

  if (m_program == 0 && !m_pFormatContext->nb_programs)
    return false;

  if (m_initialProgramNumber != UINT_MAX)
  {
    for (unsigned int i = 0; i < m_pFormatContext->nb_programs; ++i)
    {
      if (m_pFormatContext->programs[i]->program_num == static_cast<int>(m_initialProgramNumber))
      {
        m_newProgram = i;
        m_initialProgramNumber = UINT_MAX;
        break;
      }
    }
    if (m_initialProgramNumber != UINT_MAX)
      return false;
  }

  if (m_program != m_newProgram)
  {
    m_program = m_newProgram;
    return true;
  }

  if (m_pFormatContext->programs[m_program]->nb_stream_indexes != m_streamsInProgram)
    return true;

  if (m_program >= m_pFormatContext->nb_programs)
    return true;

  for (unsigned int i = 0; i < m_pFormatContext->programs[m_program]->nb_stream_indexes; i++)
  {
    int idx = m_pFormatContext->programs[m_program]->stream_index[i];
    if (m_pFormatContext->streams[idx]->discard >= AVDISCARD_ALL)
      continue;
#ifdef HAVE_DVBRIDGE
    // joined to the base layer while reading: it has no stream of the player to compare with
    if (idx == m_dvEnhancementIndex)
      continue;
#endif
    CDemuxStream* stream = GetStream(idx);
    if (!stream)
      return true;
    if (m_pFormatContext->streams[idx]->codecpar->codec_id != stream->codec)
      return true;
    if (m_pFormatContext->streams[idx]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
    {
      CDemuxStreamAudioFFmpeg* audiostream = dynamic_cast<CDemuxStreamAudioFFmpeg*>(stream);
      int codecparChannels = m_pFormatContext->streams[idx]->codecpar->ch_layout.nb_channels;
      if (audiostream && codecparChannels != audiostream->iChannels)
      {
        return true;
      }
    }
    if (m_pFormatContext->streams[idx]->codecpar->extradata_size !=
        static_cast<int>(stream->extraData.GetSize()))
      return true;
  }
  return false;
}

unsigned int CDVDDemuxFFmpeg::HLSSelectProgram()
{
  unsigned int prog = UINT_MAX;

  int bandwidth = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_NETWORK_BANDWIDTH) * 1000;
  if (bandwidth <= 0)
    bandwidth = INT_MAX;

  int selectedBitrate = 0;
  int selectedRes = 0;
  for (unsigned int i = 0; i < m_pFormatContext->nb_programs; ++i)
  {
    int strBitrate = 0;
    AVDictionaryEntry* tag = av_dict_get(m_pFormatContext->programs[i]->metadata, "variant_bitrate", NULL, 0);
    if (tag)
      strBitrate = atoi(tag->value);
    else
      continue;

    int strRes = 0;
    for (unsigned int j = 0; j < m_pFormatContext->programs[i]->nb_stream_indexes; j++)
    {
      int idx = m_pFormatContext->programs[i]->stream_index[j];
      AVStream* pStream = m_pFormatContext->streams[idx];
      if (pStream && pStream->codecpar &&
          pStream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
      {
        strRes = pStream->codecpar->width * pStream->codecpar->height;
      }
    }

    if ((strRes && strRes < selectedRes) && selectedBitrate < bandwidth)
      continue;

    bool want = false;

    if (strBitrate <= bandwidth)
    {
      if (strBitrate > selectedBitrate || strRes > selectedRes)
        want = true;
    }
    else
    {
      if (strBitrate < selectedBitrate)
        want = true;
    }

    if (want)
    {
      selectedRes = strRes;
      selectedBitrate = strBitrate;
      prog = i;
    }
  }
  return prog;
}

void CDVDDemuxFFmpeg::ConfigureOffsetMetadata(const AVStream* pStream,
                                              const CDemuxStreamVideo* stream)
{
  ResetOffsetMetadata();

  // ISO 14496-15 avcC: the low two bits of byte 4 hold lengthSizeMinusOne
  const uint8_t* extradata = pStream->codecpar->extradata;
  if (!extradata || pStream->codecpar->extradata_size < 5 || extradata[0] != 1)
    return;
  if (stream->iFpsRate <= 0 || stream->iFpsScale <= 0)
    return;

  if (!m_offsetMetadata)
    m_offsetMetadata = std::make_shared<KODI::VIDEO::BLURAY::COffsetMetadataStore>();
  m_offsetStreamIndex = pStream->index;
  m_offsetNalLengthSize = (extradata[4] & 0x03) + 1;
  m_offsetFrameDuration = DVD_TIME_BASE * static_cast<double>(stream->iFpsScale) / stream->iFpsRate;
}

void CDVDDemuxFFmpeg::ChooseTwoViews(AVStream* pStream, CDemuxStreamVideo* st, bool inBand)
{
  // Hades: a track whose two eyes are coded as two views (H.264 MVC, as a Matroska file made of a
  // 3D Blu-ray has it; MV-HEVC, as MP4 files of spatial video and 3D films for the Vision Pro
  // have it) is announced as what its decoder gives, one picture with both eyes side by side, and
  // marked for that decoder. Only when the private data of the codec says that there is a second
  // view (and for HEVC carries what decodes it, or its packets show it: inBand), the setting
  // allows it, this build has that decoder and the container names no layout within the picture
  // (KODI::MULTIVIEW::TwoViews): any other track is the stream it always was.
  const bool h264Views = pStream->codecpar->codec_id == AV_CODEC_ID_H264 &&
                         pStream->codecpar->extradata_size > 0 &&
                         KODI::MULTIVIEW::HasMvcConfiguration(pStream->codecpar->extradata,
                                                              pStream->codecpar->extradata_size);
  const bool hevcViews = pStream->codecpar->codec_id == AV_CODEC_ID_HEVC &&
                         pStream->codecpar->extradata_size > 0 &&
                         KODI::MULTIVIEW::MvHevcDeclared(pStream->codecpar->extradata,
                                                         pStream->codecpar->extradata_size);
  if (!h264Views && !hevcViews)
    return;

  const std::string containerMode = st->stereo_mode;
  // (H.264: where the file declares the second view, as FFmpeg says it: Hades' ffmpeg-9953 reads a
  // block addition mapping of Matroska and a stream that declares it nowhere else)
  const AVDictionaryEntry* const mvcDeclared =
      av_dict_get(pStream->metadata, "mvc_configuration", nullptr, 0);
  const std::string declaredBy =
      !h264Views ? ""
      : !mvcDeclared || std::string_view(mvcDeclared->value) == "codec private"
          ? ", declared by its codec data"
      : std::string_view(mvcDeclared->value) == "block addition mapping"
          ? ", declared by a block addition mapping of the file (its codec data has no box 'mvcC')"
      : std::string_view(mvcDeclared->value) == "stream"
          ? ", declared by its stream only (a subset sequence parameter set; nothing in its codec "
            "data or the file)"
          : std::string(", declared by ") + mvcDeclared->value;
  const char* const kind =
      h264Views ? "H.264 with a second view (MVC)" : "HEVC with a second view (MV-HEVC)";
  KODI::MULTIVIEW::Track track;
  track.h264 = h264Views;
  track.hevc = hevcViews;
  const int setting = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOPLAYER_HADES3DMVC);
  CWinSystemBase* const winSystem = CServiceBroker::GetWinSystem();
  // (Hades: a display that shows two pictures side by side, AR glasses in 3D, shows 3D too)
  track.allowed = KODI::MULTIVIEW::Allowed(
      setting, winSystem && (winSystem->HasStereoDisplay() || winSystem->ShowsTwoPictures()));
  track.decoder = KODI::MULTIVIEW::DecoderOfTwoViews(pStream->codecpar->codec_id) != nullptr;
  track.extradata = pStream->codecpar->extradata;
  track.extradataSize = pStream->codecpar->extradata_size;
  track.stereoMode = containerMode;
  // (HEVC: what the container says of the eyes, as FFmpeg gives it, and its Dolby Vision)
  int disparity = 0;
  if (const AVPacketSideData* stereo =
          av_packet_side_data_get(pStream->codecpar->coded_side_data,
                                  pStream->codecpar->nb_coded_side_data, AV_PKT_DATA_STEREO3D);
      stereo && stereo->size >= sizeof(AVStereo3D))
  {
    const auto* s = reinterpret_cast<const AVStereo3D*>(stereo->data);
    track.inverted = (s->flags & AV_STEREO3D_FLAG_INVERT) != 0;
    if (s->type == AV_STEREO3D_UNSPEC || s->type == AV_STEREO3D_FRAMESEQUENCE)
      track.layout = s->view == AV_STEREO3D_VIEW_LEFT || s->view == AV_STEREO3D_VIEW_RIGHT
                         ? KODI::MULTIVIEW::ContainerLayout::ONE_EYE
                         : KODI::MULTIVIEW::ContainerLayout::TWO_VIEWS;
    else
      track.layout = KODI::MULTIVIEW::ContainerLayout::OTHER;
    // Hades: what Apple's spatial video says of its cameras and of how it is shown ('eyes' and
    // 'hfov' of 'vexu', Apple's "QuickTime and ISO Base Media File Formats and Spatial and
    // Immersive Media"): the disparity adjustment is applied (LeftEyeShift()); the hero eye, the
    // baseline of the cameras and their field of view say how the video was made, and are told
    const AVRational adjustment = s->horizontal_disparity_adjustment;
    if (hevcViews && adjustment.num != 0 && adjustment.den > 0)
      disparity = static_cast<int>(
          std::clamp<int64_t>(av_rescale(adjustment.num, 10000, adjustment.den), -10000, 10000));
    if (hevcViews && (s->primary_eye != AV_PRIMARY_EYE_NONE || s->baseline || adjustment.num != 0 ||
                      s->horizontal_field_of_view.num != 0))
      CLog::Log(LOGINFO,
                "CDVDDemuxFFmpeg::AddStream - stream {}: the container says of its two views: "
                "hero eye {}, cameras {:.3f} mm apart, horizontal field of view {:.3f} degrees, "
                "disparity adjustment {:+.4f} of the width",
                pStream->index,
                s->primary_eye == AV_PRIMARY_EYE_LEFT    ? "left"
                : s->primary_eye == AV_PRIMARY_EYE_RIGHT ? "right"
                                                         : "unsaid",
                s->baseline / 1000.0,
                s->horizontal_field_of_view.den > 0 ? av_q2d(s->horizontal_field_of_view) : 0.0,
                disparity / 10000.0);
  }
  track.dvProfile = st->dovi.dv_profile;
  track.dvCompatibility = st->dovi.dv_bl_signal_compatibility_id;
  // (Hades: a Dolby Vision 3D film whose base layer is no picture by itself, rebuilt in 3D where it can be)
  track.rebuiltIn3D = winSystem && winSystem->RebuildsDolbyVisionIn3D();
  const bool setsThere =
      h264Views || KODI::MULTIVIEW::MvHevcSecondLayer(pStream->codecpar->extradata,
                                                      pStream->codecpar->extradata_size);
  const bool keptToOne =
      hevcViews &&
      KODI::MULTIVIEW::KeptToOneView(track.dvProfile, track.dvCompatibility, track.rebuiltIn3D);
  if (const auto baseEye = KODI::MULTIVIEW::TwoViews(track))
  {
    st->multiview = true;
    st->multiviewBaseRight = *baseEye == KODI::MULTIVIEW::BaseEye::RIGHT;
    st->multiviewKeptToOne = false;
    st->multiviewDisparity = disparity;
    st->stereo_mode = KODI::MULTIVIEW::PACKED_STEREO_MODE;
    // (the depth of subtitles of a 3D Blu-ray: H.264 only)
    if (h264Views)
      ConfigureOffsetMetadata(pStream, st);
    CLog::Log(
        LOGINFO,
        "CDVDDemuxFFmpeg::AddStream - stream {}: {}{}; both views are to be decoded, the "
        "base view as the {} eye (the container says \"{}\"{}){}",
        pStream->index, kind, declaredBy, st->multiviewBaseRight ? "right" : "left", containerMode,
        track.layout == KODI::MULTIVIEW::ContainerLayout::TWO_VIEWS
            ? (track.inverted ? ", eyes reversed" : ", both eyes")
            : "",
        inBand ? "; the parameter sets of its second view were found in its first packets" : "");
    if (disparity)
    {
      const int shift = KODI::MULTIVIEW::LeftEyeShift(disparity, pStream->codecpar->width, 2);
      CLog::Log(LOGINFO,
                "CDVDDemuxFFmpeg::AddStream - stream {}: its disparity adjustment is applied: the "
                "left eye's picture goes {} pixels to the {}, the right eye's as far the other way "
                "(the scene {} the screen)",
                pStream->index, std::abs(shift), shift < 0 ? "left" : "right",
                shift < 0 ? "farther behind" : "nearer in front of");
    }
    return;
  }

  // Hades: an MV-HEVC track whose private data lacks only the parameter sets of its second view,
  // in a record of the form of 'hvcC' (Matroska), is looked for them in its first packets
  // (LookForSecondViewSets()); it is the 2D stream it always was until they are found there
  const auto lengthSize = KODI::MULTIVIEW::HvccLengthSize(pStream->codecpar->extradata,
                                                          pStream->codecpar->extradata_size);
  const auto declared = KODI::MULTIVIEW::MvHevcDeclaredLayer(pStream->codecpar->extradata,
                                                             pStream->codecpar->extradata_size);
  if (!inBand && hevcViews && !setsThere && !keptToOne && track.allowed && track.decoder &&
      lengthSize && declared &&
      KODI::MULTIVIEW::BaseEyeOfHevcContainer(track.layout, track.inverted, track.stereoMode))
  {
    KODI::MULTIVIEW::InBandSearch search;
    search.layer = *declared;
    search.lengthSize = *lengthSize;
    m_inBandSearch = std::move(search);
    m_inBandStream = pStream->index;
    CLog::Log(LOGINFO,
              "CDVDDemuxFFmpeg::AddStream - stream {}: {} whose private data does not carry the "
              "parameter sets of the second view (layer {}); they are looked for in its first "
              "packets, and it plays as 2D until they are found",
              pStream->index, kind, *declared);
    return;
  }

  // Hades: MV-HEVC of which one eye is decoded is a 2D video, also in Matroska (OneViewIs2D()); not
  // H.264, whose 3D Blu-ray copies keep the ways they have
  const bool plays2D = hevcViews && KODI::MULTIVIEW::OneViewIs2D(containerMode);
  if (plays2D)
    st->stereo_mode.clear();
  // (Hades: a Dolby Vision 3D video kept to one view says so to the player information)
  st->multiviewKeptToOne = keptToOne && track.allowed && track.decoder && setsThere;
  CLog::Log(
      LOGINFO,
      "CDVDDemuxFFmpeg::AddStream - stream {}: {}{} that is not decoded ({}); its base "
      "view plays, {}",
      pStream->index, kind, declaredBy.empty() ? declaredBy : declaredBy + ",",
      !track.allowed && setting == KODI::MULTIVIEW::SETTING_AUTOMATIC
          ? "the setting is on automatic, and the display does not say that it takes 3D nor "
            "shows two pictures side by side"
      : !track.allowed ? "the setting is off"
      : !track.decoder ? "this build has no decoder for it"
      : !setsThere     ? (inBand ? "the parameter sets of the second view are not in its private "
                                   "data, nor in its packets before the first picture of that view"
                                 : "the private data of the track does not carry the parameter "
                                   "sets of the second view")
      : keptToOne
          ? "Dolby Vision profile 20 whose base layer is in IPT-PQ-c2, which cannot be rebuilt "
            "a view at a time here (OpenGL ES 3.2 or GL_EXT_copy_image): one view is "
            "rebuilt with its Dolby Vision metadata, in 2D"
          : "the container names another layout, or one eye only",
      plays2D ? "as the 2D video it is (its container says \"" + containerMode + "\")" : "as before");
}

void CDVDDemuxFFmpeg::LookForSecondViewSets(CDemuxStream* stream, const DemuxPacket& packet)
{
  const KODI::MULTIVIEW::InBand found =
      KODI::MULTIVIEW::LookInPacket(*m_inBandSearch, packet.pData, packet.iSize);
  if (found == KODI::MULTIVIEW::InBand::LOOKING)
    return;
  const KODI::MULTIVIEW::InBandSearch search = std::move(*m_inBandSearch);
  m_inBandSearch.reset();
  AVStream* pStream = m_pFormatContext->streams[m_inBandStream];
  auto* video = dynamic_cast<CDemuxStreamVideo*>(stream);
  // ... and one that plays its base view alone after all is the 2D video that ChooseTwoViews() makes of
  // it: opened again as that, before this packet is decoded
  const auto playsAs2D = [video]
  {
    if (video && KODI::MULTIVIEW::OneViewIs2D(video->stereo_mode))
    {
      video->stereo_mode.clear();
      video->changes++;
    }
  };
  if (found == KODI::MULTIVIEW::InBand::NOT_THERE || !video)
  {
    CLog::Log(LOGINFO,
              "CDVDDemuxFFmpeg: stream {}: the parameter sets of the second view are not in its "
              "packets before the first picture of that view ({} packets looked through): it "
              "plays as 2D, its base view, as before",
              m_inBandStream, search.packets);
    playsAs2D();
    return;
  }
  std::vector<uint8_t> record = KODI::MULTIVIEW::HvccWithSets(
      pStream->codecpar->extradata, pStream->codecpar->extradata_size, search);
  uint8_t* extradata =
      record.empty()
          ? nullptr
          : static_cast<uint8_t*>(av_mallocz(record.size() + AV_INPUT_BUFFER_PADDING_SIZE));
  if (!extradata)
  {
    CLog::Log(LOGINFO,
              "CDVDDemuxFFmpeg: stream {}: the parameter sets of the second view found in its "
              "packets cannot be added to its private data: it plays as 2D, as before",
              m_inBandStream);
    playsAs2D();
    return;
  }
  std::memcpy(extradata, record.data(), record.size());
  av_freep(&pStream->codecpar->extradata);
  pStream->codecpar->extradata = extradata;
  pStream->codecpar->extradata_size = static_cast<int>(record.size());
  CLog::Log(LOGINFO,
            "CDVDDemuxFFmpeg: stream {}: {} sequence and {} picture parameter sets of its second "
            "view found in its first {} packets, before the first picture of that view",
            m_inBandStream, search.sps.size(), search.pps.size(), search.packets);
  ChooseTwoViews(pStream, video, true);
  video->extraData =
      FFmpegExtraData(pStream->codecpar->extradata, pStream->codecpar->extradata_size);
  // VideoPlayer opens the codec of the stream again with what it is now (CheckStreamChanges()),
  // before this packet is decoded
  video->changes++;
}

void CDVDDemuxFFmpeg::ReadOffsetMetadata(const DemuxPacket& packet)
{
  // Enough access units to cover a couple of GOPs before concluding the stream has none
  constexpr unsigned int ACCESS_UNITS_BEFORE_GIVING_UP{120};

  KODI::VIDEO::BLURAY::OffsetMetadata metadata;
  if (!KODI::VIDEO::BLURAY::ParseOffsetMetadataAvcc(packet.pData, packet.iSize,
                                                    m_offsetNalLengthSize, metadata))
  {
    m_offsetMetadata->NoteFrame(packet.pts);

    if (!m_loggedOffsetMetadata && !m_loggedOffsetMetadataMissing &&
        ++m_offsetAccessUnitsWithout == ACCESS_UNITS_BEFORE_GIVING_UP)
    {
      m_loggedOffsetMetadataMissing = true;
      // Hades: without debug logging, as the subtitles' depth depends on it
      CLog::Log(LOGINFO,
                "CDVDDemuxFFmpeg - expected plane offsets in the MVC dependent view, found none "
                "in {} access units: the depth setting places the subtitles",
                m_offsetAccessUnitsWithout);
    }
    return;
  }

  m_offsetAccessUnitsWithout = 0;
  if (!m_loggedOffsetMetadata)
  {
    m_loggedOffsetMetadata = true;
    CLog::Log(LOGINFO,
              "CDVDDemuxFFmpeg - the MVC dependent view carries plane offsets: {} sequence(s), "
              "{} frame(s) in the first GOP",
              metadata.sequences, metadata.frames);
  }

  m_offsetMetadata->Add(packet.pts, m_offsetFrameDuration, std::move(metadata));
}

void CDVDDemuxFFmpeg::ResetOffsetMetadata()
{
  // Keep the store itself: CVideoPlayer holds a reference to it across a stream rebuild
  if (m_offsetMetadata)
    m_offsetMetadata->Flush();
  m_offsetStreamIndex = -1;
  m_offsetNalLengthSize = 0;
  m_offsetFrameDuration = 0.0;
  m_offsetAccessUnitsWithout = 0;
  m_loggedOffsetMetadata = false;
  m_loggedOffsetMetadataMissing = false;
}

std::string CDVDDemuxFFmpeg::GetStereoModeFromMetadata(AVDictionary* pMetadata)
{
  std::string stereoMode;
  AVDictionaryEntry* tag = NULL;

  // matroska
  tag = av_dict_get(pMetadata, "stereo_mode", NULL, 0);
  if (tag && tag->value)
    stereoMode = tag->value;

  // asf / wmv
  if (stereoMode.empty())
  {
    tag = av_dict_get(pMetadata, "Stereoscopic", NULL, 0);
    if (tag && tag->value)
    {
      tag = av_dict_get(pMetadata, "StereoscopicLayout", NULL, 0);
      if (tag && tag->value)
        stereoMode = ConvertCodecToInternalStereoMode(tag->value, WmvToInternalStereoModeMap);
    }
  }

  return stereoMode;
}

std::string CDVDDemuxFFmpeg::ConvertCodecToInternalStereoMode(const std::string &mode, const StereoModeConversionMap* conversionMap)
{
  size_t i = 0;
  while (conversionMap[i].name)
  {
    if (mode == conversionMap[i].name)
      return conversionMap[i].mode;
    i++;
  }
  return "";
}

void CDVDDemuxFFmpeg::ParsePacket(AVPacket* pkt)
{
  AVStream* st = m_pFormatContext->streams[pkt->stream_index];

  if (st && st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
  {
    auto parser = m_parsers.find(st->index);
    if (parser == m_parsers.end())
    {
      m_parsers.insert(std::make_pair(st->index, std::make_unique<CDemuxParserFFmpeg>()));
      parser = m_parsers.find(st->index);

      parser->second->m_parserCtx = av_parser_init(st->codecpar->codec_id);

      const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
      if (codec == nullptr)
      {
        CLog::Log(LOGERROR, "{} - can't find decoder", __FUNCTION__);
        m_parsers.erase(parser);
        return;
      }
      parser->second->m_codecCtx = avcodec_alloc_context3(codec);
    }

    CDemuxStream* stream = GetStream(st->index);
    if (!stream)
      return;

    if (parser->second->m_parserCtx && parser->second->m_parserCtx->parser &&
        parser->second->m_codecCtx && !st->codecpar->extradata)
    {
      FFmpegExtraData retExtraData = GetPacketExtradata(pkt, st->codecpar);
      if (retExtraData)
      {
        st->codecpar->extradata_size = retExtraData.GetSize();
        st->codecpar->extradata = retExtraData.TakeData();

        parser->second->m_codecCtx->extradata = st->codecpar->extradata;
        parser->second->m_codecCtx->extradata_size = st->codecpar->extradata_size;
        uint8_t* outbufptr;
        int bufSize;
        parser->second->m_parserCtx->flags |= PARSER_FLAG_COMPLETE_FRAMES;
        int ret =
            av_parser_parse2(parser->second->m_parserCtx, parser->second->m_codecCtx, &outbufptr,
                             &bufSize, pkt->data, pkt->size, pkt->pts, pkt->dts, pkt->pos);
        parser->second->m_codecCtx->extradata = nullptr;
        parser->second->m_codecCtx->extradata_size = 0;

        if (ret < 0)
        {
          CLog::LogF(LOGERROR, "error parsing packet: {}", ret);
          return;
        }

        if (parser->second->m_parserCtx->width != 0)
        {
          st->codecpar->width = parser->second->m_parserCtx->width;
          st->codecpar->height = parser->second->m_parserCtx->height;
        }
        else
        {
          CLog::Log(LOGERROR, "CDVDDemuxFFmpeg::ParsePacket() invalid width/height");
        }
      }
    }
  }
}

TRANSPORT_STREAM_STATE CDVDDemuxFFmpeg::TransportStreamAudioState()
{
  AVStream* st = nullptr;
  bool hasAudio = false;

  if (m_program != UINT_MAX)
  {
    for (unsigned int i = 0; i < m_pFormatContext->programs[m_program]->nb_stream_indexes; i++)
    {
      int idx = m_pFormatContext->programs[m_program]->stream_index[i];
      st = m_pFormatContext->streams[idx];
      if (st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
      {
        if (idx == m_pkt.pkt.stream_index && m_pkt.pkt.dts != AV_NOPTS_VALUE)
        {
          if (!m_startTime)
          {
            m_startTime =
                av_rescale(m_pkt.pkt.dts, st->time_base.num, st->time_base.den) - 0.000001;
            m_seekStream = idx;
          }
          return TRANSPORT_STREAM_STATE::READY;
        }
        hasAudio = true;
      }
    }
  }
  else
  {
    for (unsigned int i = 0; i < m_pFormatContext->nb_streams; i++)
    {
      st = m_pFormatContext->streams[i];
      if (st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
      {
        if (static_cast<int>(i) == m_pkt.pkt.stream_index && m_pkt.pkt.dts != AV_NOPTS_VALUE)
        {
          if (!m_startTime)
          {
            m_startTime =
                av_rescale(m_pkt.pkt.dts, st->time_base.num, st->time_base.den) - 0.000001;
            m_seekStream = i;
          }
          return TRANSPORT_STREAM_STATE::READY;
        }
        hasAudio = true;
      }
    }
  }
  if (hasAudio && m_startTime)
    return TRANSPORT_STREAM_STATE::READY;

  return (hasAudio) ? TRANSPORT_STREAM_STATE::NOTREADY : TRANSPORT_STREAM_STATE::NONE;
}

TRANSPORT_STREAM_STATE CDVDDemuxFFmpeg::TransportStreamVideoState()
{
  AVStream* st = nullptr;
  bool hasVideo = false;

  if (m_program == 0 && !m_pFormatContext->nb_programs)
    return TRANSPORT_STREAM_STATE::NONE;

  if (m_program != UINT_MAX)
  {
    for (unsigned int i = 0; i < m_pFormatContext->programs[m_program]->nb_stream_indexes; i++)
    {
      int idx = m_pFormatContext->programs[m_program]->stream_index[i];
      st = m_pFormatContext->streams[idx];
      if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
      {
        if (idx == m_pkt.pkt.stream_index && m_pkt.pkt.dts != AV_NOPTS_VALUE &&
            st->codecpar->extradata)
        {
          if (!m_startTime)
          {
            m_startTime =
                av_rescale(m_pkt.pkt.dts, st->time_base.num, st->time_base.den) - 0.000001;
            m_seekStream = idx;
          }
          return TRANSPORT_STREAM_STATE::READY;
        }
        hasVideo = true;
      }
    }
  }
  else
  {
    for (unsigned int i = 0; i < m_pFormatContext->nb_streams; i++)
    {
      st = m_pFormatContext->streams[i];
      if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
      {
        if (static_cast<int>(i) == m_pkt.pkt.stream_index && m_pkt.pkt.dts != AV_NOPTS_VALUE &&
            st->codecpar->extradata)
        {
          if (!m_startTime)
          {
            m_startTime =
                av_rescale(m_pkt.pkt.dts, st->time_base.num, st->time_base.den) - 0.000001;
            m_seekStream = i;
          }
          return TRANSPORT_STREAM_STATE::READY;
        }
        hasVideo = true;
      }
    }
  }
  if (hasVideo && m_startTime)
    return TRANSPORT_STREAM_STATE::READY;

  return (hasVideo) ? TRANSPORT_STREAM_STATE::NOTREADY : TRANSPORT_STREAM_STATE::NONE;
}

bool CDVDDemuxFFmpeg::IsTransportStreamReady()
{
  if (!m_checkTransportStream)
    return true;

  if (m_program == 0 && !m_pFormatContext->nb_programs)
    return false;

  TRANSPORT_STREAM_STATE state = TransportStreamVideoState();
  if (state == TRANSPORT_STREAM_STATE::NONE)
    state = TransportStreamAudioState();

  return state == TRANSPORT_STREAM_STATE::READY;
}

void CDVDDemuxFFmpeg::ResetVideoStreams()
{
  AVStream* st;
  for (unsigned int i = 0; i < m_pFormatContext->nb_streams; i++)
  {
    st = m_pFormatContext->streams[i];
    if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO)
    {
      av_freep(&st->codecpar->extradata);
      st->codecpar->extradata_size = 0;
    }
  }
}

void CDVDDemuxFFmpeg::GetL16Parameters(int &channels, int &samplerate)
{
  std::string content;
  if (XFILE::CCurlFile::GetContentType(m_pInput->GetURL(), content))
  {
    StringUtils::ToLower(content);
    const size_t len = content.length();
    size_t pos = content.find(';');
    while (pos < len)
    {
      // move to the next non-whitespace character
      pos = content.find_first_not_of(" \t", pos + 1);

      if (pos != std::string::npos)
      {
        if (content.compare(pos, 9, "channels=", 9) == 0)
        {
          pos += 9; // move position to char after 'channels='
          size_t len = content.find(';', pos);
          if (len != std::string::npos)
            len -= pos;
          std::string no_channels(content, pos, len);
          // as we don't support any charset with ';' in name
          StringUtils::Trim(no_channels, " \t");
          if (!no_channels.empty())
          {
            int val = strtol(no_channels.c_str(), NULL, 0);
            if (val > 0)
              channels = val;
            else
              CLog::Log(LOGDEBUG, "CDVDDemuxFFmpeg::{} - no parameter for channels", __FUNCTION__);
          }
        }
        else if (content.compare(pos, 5, "rate=", 5) == 0)
        {
          pos += 5; // move position to char after 'rate='
          size_t len = content.find(';', pos);
          if (len != std::string::npos)
            len -= pos;
          std::string rate(content, pos, len);
          // as we don't support any charset with ';' in name
          StringUtils::Trim(rate, " \t");
          if (!rate.empty())
          {
            int val = strtol(rate.c_str(), NULL, 0);
            if (val > 0)
              samplerate = val;
            else
              CLog::Log(LOGDEBUG, "CDVDDemuxFFmpeg::{} - no parameter for samplerate",
                        __FUNCTION__);
          }
        }
        pos = content.find(';', pos); // find next parameter
      }
    }
  }
}

// Hades: the pictures of a HEVC stream have the colour description of the VUI of its sequence
// parameter sets wherever it has one (its decoder, PROGRESSIVE_VIDEO::HevcVuiColour()), but
// libavformat leaves the container's in the parameters of the stream. A Matroska or MP4 file that
// says BT.2020-10 (or BT.709, or no transfer) for a stream whose VUI says HLG was HLG on the display
// but SDR for everything decided before its first picture: its HDR type, the change of mode held for
// its HDR signalling, HLG sent as Dolby Vision, the whole-number multiples of its frame rate, the
// library. Where the VUI says PQ or HLG and the container another transfer, the stream is taken as
// its decoder gives it. Not the other way round: a VUI of BT.2020-10 (or BT.709) where the container
// says HLG is how an HLG stream speaks to decoders that do not know HLG, with an alternative transfer
// characteristics SEI in its packets that says HLG (DVB's HLG10: CDVHdr10Plus), so the container's
// HLG stays, and the log says so. Nothing else changes.
void CDVDDemuxFFmpeg::TakeDecoderColour(AVStream* pStream)
{
  AVCodecParameters* par = pStream->codecpar;
  if (par->codec_id != AV_CODEC_ID_HEVC || !par->extradata || par->extradata_size <= 0)
    return;
  const std::optional<PROGRESSIVE_VIDEO::Colour> vui =
      PROGRESSIVE_VIDEO::HevcVuiColour(par->extradata, static_cast<size_t>(par->extradata_size));
  if (!vui || vui->transfer == par->color_trc)
    return;
  const auto hdr = [](int transfer)
  { return transfer == AVCOL_TRC_SMPTE2084 || transfer == AVCOL_TRC_ARIB_STD_B67; };
  const auto name = [](int transfer)
  {
    const char* n = av_color_transfer_name(static_cast<AVColorTransferCharacteristic>(transfer));
    return n ? n : "?";
  };
  if (!hdr(vui->transfer))
  {
    if (hdr(par->color_trc))
      CLog::Log(LOGINFO,
                "CDVDDemuxFFmpeg: stream {}: the container says the transfer {} and the VUI of its "
                "HEVC sequence parameter set {}: the container's is kept (an alternative transfer "
                "characteristics SEI in its packets may say HLG, as DVB's HLG10 does)",
                pStream->index, name(par->color_trc), name(vui->transfer));
    return;
  }
  CLog::Log(
      LOGINFO,
      "CDVDDemuxFFmpeg: stream {}: the container says the transfer {} (primaries {}, matrix "
      "{}) and the VUI of its HEVC sequence parameter set {} (primaries {}, matrix {}), which "
      "its decoder gives its pictures: taken as the VUI says",
      pStream->index, name(par->color_trc), static_cast<int>(par->color_primaries),
      static_cast<int>(par->color_space), name(vui->transfer), vui->primaries, vui->matrix);
  par->color_primaries = static_cast<AVColorPrimaries>(vui->primaries);
  par->color_trc = static_cast<AVColorTransferCharacteristic>(vui->transfer);
  par->color_space = static_cast<AVColorSpace>(vui->matrix);
}

StreamHdrType CDVDDemuxFFmpeg::DetermineHdrType(AVStream* pStream)
{
  StreamHdrType hdrType = StreamHdrType::HDR_TYPE_NONE;

  if (av_packet_side_data_get(pStream->codecpar->coded_side_data,
                              pStream->codecpar->nb_coded_side_data,
                              AV_PKT_DATA_DOVI_CONF)) // DoVi
    hdrType = StreamHdrType::HDR_TYPE_DOLBYVISION;
  else if (pStream->codecpar->color_trc == AVCOL_TRC_SMPTE2084) // HDR10
    hdrType = StreamHdrType::HDR_TYPE_HDR10;
  else if (pStream->codecpar->color_trc == AVCOL_TRC_ARIB_STD_B67) // HLG
    hdrType = StreamHdrType::HDR_TYPE_HLG;
  // file could be SMPTE2086 which FFmpeg currently returns as unknown
  // so use the presence of static metadata to detect it
  else if (av_packet_side_data_get(pStream->codecpar->coded_side_data,
                                   pStream->codecpar->nb_coded_side_data,
                                   AV_PKT_DATA_MASTERING_DISPLAY_METADATA))
    hdrType = StreamHdrType::HDR_TYPE_HDR10;

  return hdrType;
}
