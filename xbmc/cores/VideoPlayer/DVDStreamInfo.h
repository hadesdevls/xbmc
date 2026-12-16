/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDDemuxers/DVDDemux.h"

#include <string_view>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/dovi_meta.h>
}

#define CODEC_FORCE_SOFTWARE 0x01
#define CODEC_ALLOW_FALLBACK 0x02
// Hades: a platform decoder handed the stream back (CDVDVideoCodec::VC_HANDBACK): none is tried
#define CODEC_HANDED_BACK 0x04

class CDemuxStream;
struct DemuxCryptoSession;

class CDVDStreamInfo
{
public:
  CDVDStreamInfo();
  CDVDStreamInfo(const CDVDStreamInfo &right, bool withextradata = true);
  CDVDStreamInfo(const CDemuxStream &right, bool withextradata = true);

  ~CDVDStreamInfo();

  void Clear(); // clears current information
  bool Equal(const CDVDStreamInfo& right, int compare);
  bool Equal(const CDemuxStream &right, bool withextradata);

  void Assign(const CDVDStreamInfo &right, bool withextradata);
  void Assign(const CDemuxStream &right, bool withextradata);

  enum
  {
    COMPARE_EXTRADATA = 1,
    COMPARE_ID = 2,
    COMPARE_ALL = 3,
  };

  AVCodecID codec;
  StreamType type;
  int uniqueId;
  int demuxerId = -1;
  int source{STREAM_SOURCE_NONE};
  int flags;
  std::string filename;
  bool dvd;
  int codecOptions;

  // VIDEO
  int fpsscale; // scale of 1001 and a rate of 60000 will result in 59.94 fps
  int fpsrate;
  bool interlaced;
  bool softTelecine; //!< Hades: see CDemuxStreamVideo::softTelecine
  //! Hades: see CDemuxStreamVideo::filmCadence, codedFpsRate and codedFpsScale
  KODI::FIELDCADENCE::Cadence filmCadence;
  int codedFpsRate;
  int codedFpsScale;
  //! FFmpeg's decoder never marks a picture of the stream as interlaced (PROGRESSIVE_VIDEO::Check()):
  //! a mode at its own frame rate may be chosen for it, 25 Hz for 25 fps. Not compared: it follows
  //! from codec, extradata and interlaced.
  bool progressive;
  std::string_view progressiveReason; //!< for the log
  //! Hades: progressive by what the picture timing of its first access units said
  //! (CDemuxStreamVideo::progressiveByTiming): native Dolby Vision output does not take it
  //! (CVideoPlayer::OpenVideoStream())
  bool progressiveByTiming;
  int height; // height of the stream reported by the demuxer
  int width; // width of the stream reported by the demuxer
  double aspect; // display aspect as reported by demuxer
  bool vfr; // variable framerate
  bool stills; // there may be odd still frames in video
  //! Hades: the pictures are stills that wait for their time, an hour apart (the test patterns of
  //! /usr/share/hades/patterns) or a slide away (the still of a photo of HDR, pictures/HdrPicture.h):
  //! VideoPlayerVideo takes no wait for one as a stall
  bool hadesStills{false};
  int level; // encoder level of the stream reported by the decoder. used to qualify hw decoders.
  int profile; // encoder profile of the stream reported by the decoder. used to qualify hw decoders.
  bool ptsinvalid;  // pts cannot be trusted (avi's).
  bool forced_aspect; // aspect is forced from container
  KODI::CONTAINER_CROP::Crop crop; //!< Hades: CDemuxStreamVideo::crop (ContainerCrop.h)
  int orientation; // orientation of the video in degrees counter clockwise
  int bitsperpixel;
  int bitdepth;
  StreamHdrType hdrType;
  AVColorSpace colorSpace;
  AVColorRange colorRange;
  AVColorPrimaries colorPrimaries;
  AVColorTransferCharacteristic colorTransferCharacteristic;
  std::shared_ptr<AVMasteringDisplayMetadata> masteringMetadata;
  std::shared_ptr<AVContentLightMetadata> contentLightMetadata;
  std::string stereo_mode; // stereoscopic 3d mode
  //! Hades: the two eyes are coded as two views (H.264 MVC, MV-HEVC), decoded by a decoder that
  //! outputs both and put side by side (see KODI::MULTIVIEW); and whether the base view is the
  //! right eye
  bool multiview{false};
  bool multiviewBaseRight{false};
  //! Hades: ... or only the base view plays, of a Dolby Vision stream whose base layer is no
  //! picture by itself (CDemuxStreamVideo::multiviewKeptToOne)
  bool multiviewKeptToOne{false};
  //! Hades: the disparity adjustment of the two views (CDemuxStreamVideo::multiviewDisparity)
  int multiviewDisparity{0};
  AVDOVIDecoderConfigurationRecord dovi{};
#ifdef HAVE_DVBRIDGE
  FFmpegExtraData doviELConfig;
  //! Hades: Dolby Vision made from the stream's HDR10+ metadata (CDemuxStreamVideo::doviFromHdr10Plus)
  bool doviFromHdr10Plus{false};
  //! Hades: Dolby Vision measured from the picture (CDemuxStreamVideo::doviMeasured)
  bool doviMeasured{false};
  //! Hades: ... of an HLG stream, whose picture is converted to PQ (CDemuxStreamVideo::doviFromHlg)
  bool doviFromHlg{false};
  //! Hades: Dolby Vision of its own with HDR10+ metadata of its own, and sent as that HDR10+
  //! (CDemuxStreamVideo::doviHdr10Plus, doviHdr10PlusWins; only the second makes another stream)
  bool doviHdr10Plus{false};
  bool doviHdr10PlusWins{false};
#endif

  // Dolby Vision profile 8 compatibility IDs 1 and 4 identify HDR10 and HLG
  // base layers respectively.
  // Hades: and those of profile 10, the Dolby Vision of AV1 (10.1 and 10.4)
  bool HasHDR10DolbyVisionBaseLayer() const
  {
    return (dovi.dv_profile == 8 || dovi.dv_profile == 10) &&
           dovi.dv_bl_signal_compatibility_id == 1;
  }
  bool HasHLGDolbyVisionBaseLayer() const
  {
    return (dovi.dv_profile == 8 || dovi.dv_profile == 10) &&
           dovi.dv_bl_signal_compatibility_id == 4;
  }

  // AUDIO
  int channels;
  int samplerate;
  int bitrate;
  int blockalign;
  int bitspersample;
  uint64_t channellayout;

  // SUBTITLE

  // CODEC EXTRADATA
  FFmpegExtraData extradata; // extra data for codec to use
  unsigned int codec_tag; // extra identifier hints for decoding

  // Crypto initialization Data
  std::shared_ptr<DemuxCryptoSession> cryptoSession;
  std::shared_ptr<ADDON::IAddonProvider> externalInterfaces;

  bool operator==(const CDVDStreamInfo& right) { return Equal(right, COMPARE_ALL); }
  bool operator!=(const CDVDStreamInfo& right) { return !Equal(right, COMPARE_ALL); }

  CDVDStreamInfo& operator=(const CDVDStreamInfo& right)
  {
    if (this != &right)
      Assign(right, true);

    return *this;
  }

  bool operator==(const CDemuxStream& right)
  {
    return Equal(CDVDStreamInfo(right, true), COMPARE_ALL);
  }
  bool operator!=(const CDemuxStream& right)
  {
    return !Equal(CDVDStreamInfo(right, true), COMPARE_ALL);
  }

  CDVDStreamInfo& operator=(const CDemuxStream& right)
  {
    Assign(right, true);
    return *this;
  }
};
