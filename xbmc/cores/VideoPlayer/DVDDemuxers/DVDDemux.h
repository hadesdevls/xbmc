/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Interface/StreamInfo.h"
#include "cores/FFmpeg.h"
#include "cores/VideoPlayer/ContainerCrop.h"
#include "cores/VideoPlayer/FieldCadence.h"
#include "utils/LanguageTag.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include <fmt/format.h>

#ifndef __GNUC__
#pragma warning(push)
#pragma warning(disable : 4244)
#endif

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavcodec/defs.h>
#include <libavutil/dovi_meta.h>
#include <libavutil/mastering_display_metadata.h>
}

#ifndef __GNUC__
#pragma warning(pop)
#endif

struct DemuxPacket;
struct DemuxCryptoSession;

namespace ADDON
{
class IAddonProvider;
}

enum class StreamType
{
  NONE = 0, // if unknown
  AUDIO, // audio stream
  VIDEO, // video stream
  DATA, // data stream
  SUBTITLE, // subtitle stream
  TELETEXT, // Teletext data stream
  RADIO_RDS, // Radio RDS data stream
  AUDIO_ID3 // Audio ID3 data stream
};

template<>
struct fmt::formatter<StreamType> : fmt::formatter<std::string_view>
{
  template<typename FormatContext>
  constexpr auto format(const StreamType& type, FormatContext& ctx) const
  {
    return fmt::formatter<std::string_view>::format(enumToStreamType(type), ctx);
  }

private:
  static constexpr std::string_view enumToStreamType(StreamType type)
  {
    using namespace std::literals::string_view_literals;
    switch (type)
    {
      using enum StreamType;
      case NONE:
        return "none"sv;
      case AUDIO:
        return "audio"sv;
      case VIDEO:
        return "video"sv;
      case DATA:
        return "data"sv;
      case SUBTITLE:
        return "subtitle"sv;
      case TELETEXT:
        return "teletext"sv;
      case RADIO_RDS:
        return "radio rds"sv;
      case AUDIO_ID3:
        return "audio id3"sv;
    }
    throw std::invalid_argument("no streamtype string found");
  }
};

enum StreamSource
{
  STREAM_SOURCE_NONE = 0x000,
  STREAM_SOURCE_DEMUX = 0x100,
  STREAM_SOURCE_NAV = 0x200,
  STREAM_SOURCE_DEMUX_SUB = 0x300,
  STREAM_SOURCE_TEXT = 0x400,
  STREAM_SOURCE_VIDEOMUX = 0x500
};

#define STREAM_SOURCE_MASK(a) ((a)&0xf00)

/*
 * CDemuxStream
 * Base class for all demuxer streams
 */
class CDemuxStream
{
public:
  CDemuxStream() = default;
  explicit CDemuxStream(StreamType t) : type(t) {}
  virtual ~CDemuxStream() = default;
  CDemuxStream(CDemuxStream&&) = default;

  virtual std::string GetStreamName();

  int uniqueId{0}; // unique stream id
  int dvdNavId{0};
  int64_t demuxerId{-1}; // id of the associated demuxer
  AVCodecID codec{AV_CODEC_ID_NONE};
  unsigned int codec_fourcc{0}; // if available
  int profile{
      AV_PROFILE_UNKNOWN}; // encoder profile of the stream reported by the decoder. used to qualify hw decoders.
  int level{
      AV_LEVEL_UNKNOWN}; // encoder level of the stream reported by the decoder. used to qualify hw decoders.
  StreamType type{StreamType::NONE};
  int source{STREAM_SOURCE_NONE};

  int iDuration{0}; // in mseconds
  void* pPrivate{nullptr}; // private pointer for the demuxer
  FFmpegExtraData extraData;

  StreamFlags flags{StreamFlags::FLAG_NONE};
  KODI::UTILS::CLanguageTag language; // empty when the container declares no language at all
  bool disabled{false}; // set when stream is disabled. (when no decoder exists)

  std::string name;
  std::string codecName;

  int changes{0}; // increment on change which player may need to know about

  std::shared_ptr<DemuxCryptoSession> cryptoSession;
  std::shared_ptr<ADDON::IAddonProvider> externalInterfaces;
};

class CDemuxStreamVideo : public CDemuxStream
{
public:
  CDemuxStreamVideo() : CDemuxStream(StreamType::VIDEO) {}

  ~CDemuxStreamVideo() override = default;
  int iFpsScale = 0; // scale of 1000 and a rate of 29970 will result in 29.97 fps
  int iFpsRate = 0;
  bool interlaced = false; // unknown or progressive => false, otherwise true.
  //! Hades: a film with soft telecine, which the demuxer found out from the flags of its pictures
  //! (KODI::MPEG2::CSoftTelecineDetector): each picture is shown once, at the pace of the film
  //! (VideoPlayerVideo, FilmTimer.h). iFpsRate and iFpsScale say 24000/1001 and interlaced is
  //! false.
  bool softTelecine = false;
  //! Hades: a film whose pictures are in the fields of interlaced video (3:2 pulldown, 2:2) or
  //! repeated in its frames (25 in 30), which the demuxer found out by decoding places of it before
  //! playback (KODI::FIELDCADENCE): the decoder puts each picture back together and shows it once,
  //! at the pace of the film (CDVDVideoCodecFFmpeg, VideoPlayerVideo). iFpsRate and iFpsScale say
  //! the rate of the film, and interlaced is false.
  KODI::FIELDCADENCE::Cadence filmCadence = KODI::FIELDCADENCE::Cadence::UNKNOWN;
  //! Hades: the rate of the coded frames of such a film (iFpsRate and iFpsScale before)
  int codedFpsRate = 0;
  int codedFpsScale = 0;
  //! Hades: a HEVC stream whose VUI has frame_field_info_present_flag, and whose first access
  //! units, read before playback, say whole progressive pictures in their picture timing
  //! (PROGRESSIVE_VIDEO::CPictureTimingProof, CDVDDemuxFFmpeg::PrefetchForPictureTiming()): it is
  //! progressive for Kodi (CDVDStreamInfo::progressive)
  bool progressiveByTiming = false;
  int iHeight = 0; // height of the stream reported by the demuxer
  int iWidth = 0; // width of the stream reported by the demuxer
  double fAspect = 0; // display aspect of stream
  bool bVFR = false; // variable framerate
  bool bPTSInvalid = false; // pts cannot be trusted (avi's).
  bool bForcedAspect = false; // aspect is forced from container
  //! Hades: the part of the picture that the file says is shown (ContainerCrop.h); fAspect is the
  //! display aspect ratio of that part
  KODI::CONTAINER_CROP::Crop crop;
  int iOrientation = 0; // orientation of the video in degrees counter clockwise
  int iBitsPerPixel = 0;
  int iBitRate = 0;
  int bitDepth = 0;

  AVColorSpace colorSpace = AVCOL_SPC_UNSPECIFIED;
  AVColorRange colorRange = AVCOL_RANGE_UNSPECIFIED;
  AVColorPrimaries colorPrimaries = AVCOL_PRI_UNSPECIFIED;
  AVColorTransferCharacteristic colorTransferCharacteristic = AVCOL_TRC_UNSPECIFIED;

  std::shared_ptr<AVMasteringDisplayMetadata> masteringMetaData;
  std::shared_ptr<AVContentLightMetadata> contentLightMetaData;

  std::string stereo_mode; // expected stereo mode
  //! Hades: the two eyes are coded as two views (H.264 MVC, MV-HEVC), which a decoder that
  //! outputs both gives and which go on as one picture, side by side (see KODI::MULTIVIEW);
  //! stereo_mode says that picture
  bool multiview = false;
  bool multiviewBaseRight = false; //!< ... and the base view is the right eye
  //! Hades: ... or they are, and only the base view plays because the stream is Dolby Vision whose
  //! base layer is no picture by itself (KODI::MULTIVIEW::KeptToOneView()), where both would
  //! otherwise be decoded: the player information says so
  bool multiviewKeptToOne = false;
  //! Hades: ... the disparity adjustment that the container gives the two views (Apple's spatial
  //! video: 'dadj'), in ten-thousandths of the width of a view; 0 where none
  //! (KODI::MULTIVIEW::LeftEyeShift())
  int multiviewDisparity = 0;
  StreamHdrType hdr_type = StreamHdrType::HDR_TYPE_NONE; // type of HDR for this stream (hdr10, etc)
  AVDOVIDecoderConfigurationRecord dovi{};
#ifdef HAVE_DVBRIDGE
  FFmpegExtraData doviELConfig;
  //! Hades: the stream was HDR10+ and is Dolby Vision with metadata made from its HDR10+ metadata
  //! (CDVHdr10Plus, DVBRIDGE::Hdr10PlusAsDolbyVision())
  bool doviFromHdr10Plus = false;
  //! Hades: the stream was HDR10 and is Dolby Vision with metadata measured from the picture
  //! (CDVHdr10Plus, DVBRIDGE::Hdr10AsDolbyVision())
  bool doviMeasured = false;
  //! Hades: ... and the stream is HLG, sent as Dolby Vision profile 8.1 with its picture converted
  //! to PQ
  //! (with doviMeasured; CDVHdr10Plus::HlgMeasurable(), DVBRIDGE::HlgAsDolbyVision(),
  //! videoscreen.hadeshlgasdv)
  bool doviFromHlg = false;
  //! Hades: Dolby Vision of its own whose packets carry HDR10+ metadata of their own too
  //! (CDVDDemuxFFmpeg::ProbeDualHdr10Plus()); and sent as that HDR10+ (DVBRIDGE::DualVerdictOf(),
  //! videoscreen.hadesdualhdr): its base layer with its HDR10+ metadata, its Dolby Vision left aside
  bool doviHdr10Plus = false;
  bool doviHdr10PlusWins = false;
#endif
};

class CDemuxStreamAudio : public CDemuxStream
{
public:
  CDemuxStreamAudio() : CDemuxStream(StreamType::AUDIO) {}

  ~CDemuxStreamAudio() override = default;

  std::string GetStreamType() const;

  int iChannels{0};
  int iSampleRate{0};
  int iBlockAlign{0};
  int iBitRate{0};
  int iBitsPerSample{0};
  uint64_t iChannelLayout{0};
  std::string m_channelLayoutName;
};

class CDemuxStreamSubtitle : public CDemuxStream
{
public:
  CDemuxStreamSubtitle() : CDemuxStream(StreamType::SUBTITLE) {}

  std::string GetStreamType() const;
};

class CDemuxStreamTeletext : public CDemuxStream
{
public:
  CDemuxStreamTeletext() : CDemuxStream(StreamType::TELETEXT) {}
};

class CDemuxStreamAudioID3 : public CDemuxStream
{
public:
  CDemuxStreamAudioID3() : CDemuxStream(StreamType::AUDIO_ID3) {}
};

class CDemuxStreamRadioRDS : public CDemuxStream
{
public:
  CDemuxStreamRadioRDS() : CDemuxStream(StreamType::RADIO_RDS) {}
};

class CDVDDemux
{
public:
  CDVDDemux()
    : m_demuxerId(NewGuid())
  {
  }
  virtual ~CDVDDemux() = default;


  /*
   * Reset the entire demuxer (same result as closing and opening it)
   */
  virtual bool Reset() = 0;

  /*
   * Aborts any internal reading that might be stalling main thread
   * NOTICE - this can be called from another thread
   */
  virtual void Abort() {}

  /*
   * Flush the demuxer, if any data is kept in buffers, this should be freed now
   */
  virtual void Flush() = 0;

  /*
   * Read a packet, returns nullptr on error
   *
   */
  virtual DemuxPacket* Read() = 0;

  /*
   * Seek, time in msec calculated from stream start
   */
  virtual bool SeekTime(double time, bool backwards = false, double* startpts = nullptr) = 0;

  // False where SeekTime() can't succeed at all
  virtual bool CanSeek() { return true; }

  /*
   * Seek to a specified chapter.
   * startpts can be updated to the point where display should start
   */
  virtual bool SeekChapter(int chapter, double* startpts = nullptr) { return false; }

  /*
   * Get the number of chapters available
   */
  virtual int GetChapterCount() { return 0; }

  /*
   * Get current chapter
   */
  virtual int GetChapter() { return 0; }

  /*
   * Get the name of a chapter
   * \param strChapterName[out] Name of chapter
   * \param chapterIdx -1 for current chapter, else a chapter index
   */
  virtual void GetChapterName(std::string& strChapterName, int chapterIdx = -1) {}

  /*
   * Get the position of a chapter in milliseconds
   * \param[in] chapterIdx -1 for current chapter, else a chapter index
   */
  virtual std::chrono::milliseconds GetChapterPos(int chapterIdx = -1)
  {
    return std::chrono::milliseconds(0);
  }

  /*
   * Set the playspeed, if demuxer can handle different
   * speeds of playback
   */
  virtual void SetSpeed(int iSpeed) {}

  /*
   * Let demuxer know if we want to fill demux queue
   */
  virtual void FillBuffer(bool mode) {}

  /*
   * returns the total time in msec
   */
  virtual int GetStreamLength() { return 0; }

  /*
   * returns the stream or nullptr on error
   */
  virtual CDemuxStream* GetStream(int64_t demuxerId, int iStreamId) const
  {
    return GetStream(iStreamId);
  };

  virtual std::vector<CDemuxStream*> GetStreams() const = 0;

  /*
   * return nr of streams, 0 if none
   */
  virtual int GetNrOfStreams() const = 0;

  /*
   * get a list of available programs
   */
  virtual int GetPrograms(std::vector<ProgramInfo>& programs) { return 0; }

  /*
   * select programs
   */
  virtual void SetProgram(int progId) {}

  /*
   * returns opened filename
   */
  virtual std::string GetFileName() { return ""; }

  /*
   * return nr of subtitle streams, 0 if none
   */
  int GetNrOfSubtitleStreams() const;

  /*
   * return a user-presentable codec name of the given stream
   */
  virtual std::string GetStreamCodecName(int64_t demuxerId, int iStreamId)
  {
    return GetStreamCodecName(iStreamId);
  };

  /*
   * enable / disable demux stream
   * \return true if the demuxer can enable/disable streams and was asked to, false if it has no
   *         such support (the stream keeps being delivered regardless of this call)
   */
  virtual bool EnableStream(int64_t demuxerId, int id, bool enable)
  {
    return EnableStream(id, enable);
  }

  /*
  * implicitly enable and open a demux stream for playback
  */
  virtual void OpenStream(int64_t demuxerId, int id) { OpenStream(id); }

  /*
   * sets desired width / height for video stream
   * adaptive demuxers like DASH can use this to choose best fitting video stream
   */
  virtual void SetVideoResolution(unsigned int width, unsigned int height) {}

  virtual bool IsStreaming() const { return false; }

  /*
   * Whether the packets tell if they are keyframes, see DemuxPacket::keyFrame
   */
  virtual bool ReportsKeyFrames() const { return false; }

#ifdef HAVE_DVBRIDGE
  /*!
   * \brief Hades: the user chose another output for the video that plays (DVBRIDGE::OutputChoice):
   *        a stream that the demuxer made Dolby Vision, from its HDR10 picture or its HDR10+
   *        metadata, is given back where the choice now says no, and one that it did not make so
   *        is looked at again where the choice now says yes. VideoPlayer then opens the video
   *        stream again and seeks back to where it was. Nothing here for a demuxer that makes no
   *        stream Dolby Vision.
   */
  virtual void DVOutputChoiceChanged() {}

  /*!
   * \brief Hades: the video stream (its uniqueId) of a file that carries the picture twice, as Dolby
   *        Vision and as HDR10+, that the settings and the display choose
   *        (CDVDDemuxFFmpeg::ChooseHdrStream()); -1 where there is no such choice
   */
  virtual int GetPreferredVideoStream() const { return -1; }
#endif

  /*
  * return the id of the demuxer
  */
  int64_t GetDemuxerId() const { return m_demuxerId; }

protected:
  virtual bool EnableStream(int id, bool enable) { return false; }
  virtual void OpenStream(int id) {}
  virtual CDemuxStream* GetStream(int iStreamId) const = 0;
  virtual std::string GetStreamCodecName(int iStreamId) { return ""; }

  int GetNrOfStreams(StreamType streamType) const;

private:
  static int64_t NewGuid()
  {
    // Hades: atomic, as demuxers are made on several threads at once (the player's, and the jobs
    // of DVDFileInfo: thumbnails and stream details)
    static std::atomic<int64_t> guid{0};
    return guid++;
  }

  int64_t m_demuxerId{0};
};
