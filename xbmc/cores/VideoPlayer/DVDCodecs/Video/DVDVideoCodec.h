/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDResource.h"
#include "DVMetadataBuffer.h"
#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/ContainerCrop.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "cores/VideoPlayer/Process/ProcessInfo.h"

extern "C" {
#include <array>
#include <libavcodec/avcodec.h>
#include <libavutil/hdr_dynamic_metadata.h>
#include <libavutil/mastering_display_metadata.h>
}

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class CSetting;

namespace KODI::UTILS::SIDEDATA
{
struct Snapshot;
}

// when modifying these structures, make sure you update all codecs accordingly
#define FRAME_TYPE_UNDEF 0
#define FRAME_TYPE_I     1
#define FRAME_TYPE_P     2
#define FRAME_TYPE_B     3
#define FRAME_TYPE_D     4

// Dolby Vision RPU for UWP/Xbox Dolby Vision renderer effect
struct DoviRpu
{
  int profile = 0;
  int compatibilityId = 0;
  // whole RPU NAL unit (header, prefix, RPU), emulation prevention bytes removed
  std::vector<uint8_t> data;
};

// should be entirely filled by all codecs
struct VideoPicture
{
public:
  VideoPicture() = default;
  ~VideoPicture();
  VideoPicture& CopyRef(const VideoPicture &pic);
  VideoPicture& SetParams(const VideoPicture &pic);
  void Reset(); // reinitialize members, videoBuffer will be released if set!
  /*!
   * \param liveHDRMetadata the renderer gives the display the HDR static metadata of each picture
   * (CBaseRenderer::SupportsLiveHDRMetadata()): another mastering display is no other format
   */
  bool IsSameParams(const VideoPicture& pic, bool liveHDRMetadata = false) const;

  /*!
   * \brief Whether a picture of \p format is full range when its stream gives \p range. RGB with
   * no range given is full range.
   */
  static bool IsFullRange(AVColorRange range, AVPixelFormat format);

  CVideoBuffer *videoBuffer = nullptr;

  double pts; // timestamp in seconds, used in the CVideoPlayer class to keep track of pts
  double dts;
  unsigned int iFlags;
  double iRepeatPicture;
  double iDuration;
  unsigned int iFrameType         : 4;  //< see defines above // 1->I, 2->P, 3->B, 0->Undef
  AVColorSpace color_space;
  unsigned int color_range        : 1;  //< 1 indicate if we have a full range of color
  AVChromaLocation chroma_position;
  AVColorPrimaries color_primaries; // heuristics applied when original is AVCOL_PRI_UNSPECIFIED
  AVColorPrimaries m_originalColorPrimaries;
  AVColorTransferCharacteristic color_transfer;
  unsigned int colorBits = 8;
  std::string stereoMode;

  int8_t* qp_table;                //< Quantization parameters, primarily used by filters
  int qstride;
  int qscale_type;
  int pict_type;

  StreamHdrType hdrType;
  StreamHdrType hdrTypeAlt;
  std::string strDVELType;
  //! Hades: Kodi's doviRpu, renamed, as this tree has a doviRpu of its own (below, the coded RPU
  //! that the Dolby Vision bridge pairs the layers by)
  std::shared_ptr<const DoviRpu> doviRpuNal;
  CDVMetadataBuffer doviMetadata;
  int64_t doviSourcePts = AV_NOPTS_VALUE;
#ifdef HAVE_DVBRIDGE
  //! Hades: the time by which the picture is paired with its enhancement picture: that of its packet as
  //! the demuxer gave it (CDVPairingTime), and never one that the player moved or that the decoder made
  //! up; AV_NOPTS_VALUE when the packet had none, and for a stream without an enhancement layer
  int64_t doviPairingTime = AV_NOPTS_VALUE;
  //! how often the player had moved the times of the stream, or the decoder was reset, when the packet of
  //! the picture came (CDVDVideoCodecFFmpeg::AddData())
  uintptr_t doviSourceEpoch = 0;
  //! Hades: the video the picture is of (DVBRIDGE::VideoNumber() when the first packet came after its
  //! decoder was opened or reset: CDVDVideoCodecFFmpeg::AddData()); 0 not known. The Dolby Vision bridge
  //! makes the decisions of a video by it (dvbridge_cm40_video_of()), not by the video of now when it
  //! draws the picture
  unsigned int doviVideo = 0;
  //! the picture is of a stream that is reconstructed and sent as HDR10 where it is not sent
  //! natively (DVBRIDGE::ConversionEligible())
  bool doviConvert = false;
  //! ... and for an output that takes no HDR10, where it is mapped to SDR instead
  //! (DVBRIDGE::ConversionTarget::SDR), as the output was when the decoder opened
  bool doviConvertSdr = false;
  //! Hades: the base layer of the stream is known to be a picture by itself
  //! (DVBRIDGE::BaseLayerIsKnownPicture(): not profile 5), which may be shown where nothing
  //! reconstructed can be (DVBRIDGE::ConversionShowsBase())
  bool doviBaseIsPicture = false;
  //! Hades: ... it is no picture by itself, and no way of drawing shows it
  //! (DVBRIDGE::BaseLayerNeverShown()): the picture is drawn with its metadata or not at all
  bool doviBaseNever = false;
  //! Hades: the transfer of the base layer of the stream (DVBRIDGE::BaseLayerTransferOf(): SDR in
  //! BT.1886 for profile 8.2, HLG for profile 8.4, else PQ), which the bridge composes as ETSI GS
  //! CCM 001 says, or not at all
  int doviBaseTransfer = 0;
  //! Hades: the base layer is in HLG and the RPU of this picture does not declare its HDR picture
  //! in SMPTE ST 2084 (DVBRIDGE::BaseLayerComposable()): nothing says how it is composed. Never
  //! drawn natively nor reconstructed for output as HDR10: Kodi plays it from its base layer, as HLG
  bool doviBaseRefused = false;
  //! the picture is of a stream for which the user chose an output other than native (the video
  //! settings of the player, DVBRIDGE::OutputChoice): it is never drawn natively. Set by the
  //! decoder when it opens, so that the pictures decoded before a change keep the output they had
  //! until the first one after it comes
  bool doviNoNative = false;
  //! Hades: the picture is of a stream for which the user chose to send the video as SDR
  //! (DVBRIDGE::OutputChoice::SDR): an HDR picture of it goes out without HDR signalling, mapped
  //! to SDR. Set by the decoder when it opens, as doviNoNative, so that the pictures decoded before
  //! a change keep the output they had until the first one after it comes. Of any HDR picture, not
  //! only of Dolby Vision
  bool hdrAsSdrChosen = false;
  std::shared_ptr<AVFrame> doviEnhancement;
  //! Hades: the picture has an enhancement picture that was not decoded, because the RPUs of the
  //! stream say that the layer carries no residual (MEL): it is drawn as a picture whose
  //! enhancement picture is not drawn (doviEnhancement is empty)
  bool doviLayerNotDecoded = false;
  //! doviMetadata is the previous RPU, repeated by FFmpeg for an access unit that carried none
  bool doviRpuRepeated = false;
  //! Hades: the picture is of HDR10 measured as Dolby Vision (CDVDStreamInfo::doviMeasured): its
  //! doviMetadata are made when it is presented, from what the window system measures of it
  bool doviMeasured = false;
  //! Hades: the picture is of HDR10+ sent as Dolby Vision where the stream's statistics may be
  //! missing (CDVHdr10PlusFill): what it is (dvbridge_hdr10plus_next_of(): DVBRIDGE_HDR10PLUS_*);
  //! 0 for any other. One that is not of its own statistics is measured (doviMeasured).
  unsigned int doviHdr10Plus = 0;
  //! Hades: the picture was decoded by the processor (it is in system memory, not a VAAPI surface),
  //! of single-layer Dolby Vision with its own RPU, in 10-bit 4:2:0 as the decoder gave it
  //! (DVBRIDGE::CpuPicturesEligible()): the bridge takes it from the planes that Kodi's own renderer
  //! uploads (CLinuxRendererGLES::CanRenderDVBridge())
  bool doviFromCpu = false;
  //! the RPU doviMetadata was parsed from, as coded. Empty when doviRpuRepeated, and when no
  //! enhancement layer is decoded: only its pairing reads it
  CDVMetadataBuffer doviRpu;
  //! Hades: the HDR10+ metadata (SMPTE ST 2094-40) of this picture, for its mapping to the display
  //! by the bridge (dvbridge_plain::hdr10plus) and for the log: its own, or over fewer than 12
  //! pictures in a row without, those of the last one that had them, as its InfoFrame goes
  //! (KODI::UTILS::HDR10PLUS::CMetadataHold); empty without. Shared by the pictures of a scene.
  std::shared_ptr<const AVDynamicHDRPlus> hdr10PlusDynamic;
  //! Hades: the picture is of HDR10+ sent as Dolby Vision (CDVDStreamInfo::doviFromHdr10Plus): its
  //! Dolby Vision metadata are made from its HDR10+ statistics
  bool doviFromHdr10Plus = false;
#endif

  //! Hades: the picture of a packet that is decoded and not presented (DemuxPacket::decodeOnly):
  //! the decoder that sets it leaves the picture out (CDVDVideoCodecFFmpeg::GetPicture())
  bool decodeOnly = false;

  bool hasDisplayMetadata = false;
  AVMasteringDisplayMetadata displayMetadata;
  bool hasLightMetadata = false;
  AVContentLightMetadata lightMetadata;
  //! Hades: the payload of the HDR10+ vendor-specific InfoFrame of this picture, from its own
  //! HDR10+ metadata (KODI::UTILS::HDR10PLUS::MakeVsif()); nothing without
  std::optional<std::array<uint8_t, 27>> hdr10PlusVsif;
  //! Hades: the original Dolby Vision and HDR payloads of this picture for
  //! Player.Process(video.sidedata) (utils/SideData.h); made only while something reads that label,
  //! null otherwise
  std::shared_ptr<const KODI::UTILS::SIDEDATA::Snapshot> sideData;

  AVPixelFormat pixelFormat; //< source pixel format

  unsigned int iWidth;
  unsigned int iHeight;
  unsigned int iDisplayWidth;           //< width of the picture without black bars
  unsigned int iDisplayHeight;          //< height of the picture without black bars
  //! Hades: the part of the picture that the file says is shown, in 2D (ContainerCrop.h); the
  //! display size is that of the part
  KODI::CONTAINER_CROP::Crop crop;

private:
  VideoPicture(VideoPicture const&) = default;
  VideoPicture& operator=(VideoPicture const&) = default;

  bool CompareDisplayMetadata(const VideoPicture& pic) const;
};

#define DVP_FLAG_TOP_FIELD_FIRST    0x00000001
#define DVP_FLAG_REPEAT_TOP_FIELD   0x00000002  //< Set to indicate that the top field should be repeated
#define DVP_FLAG_INTERLACED         0x00000008  //< Set to indicate that this frame is interlaced
#define DVP_FLAG_DROPPED            0x00000010  //< indicate that this picture has been dropped in decoder stage, will have no data
//! Hades: a picture of a film that the decoder put back together from the fields of interlaced
//! video, or kept of the frames of a film at 25 in 30 (FieldCadence.h): it is shown at the pace of
//! the film (VideoPlayerVideo, FilmTimer.h)
#define DVP_FLAG_FILM               0x00000020

#define DVD_CODEC_CTRL_SKIPDEINT    0x01000000  //< request to skip a deinterlacing cycle, if possible
#define DVD_CODEC_CTRL_NO_POSTPROC  0x02000000  //< see GetCodecStats
#define DVD_CODEC_CTRL_HURRY        0x04000000  //< see GetCodecStats
#define DVD_CODEC_CTRL_DROP         0x08000000  //< drop in decoder or set DVP_FLAG_DROPPED, no render of frame
#define DVD_CODEC_CTRL_DROP_ANY     0x10000000  //< drop some non-reference frame
#define DVD_CODEC_CTRL_DRAIN        0x20000000  //< squeeze out pictured without feeding new packets
#define DVD_CODEC_CTRL_ROTATE       0x40000000  //< rotate if renderer does not support it

// DVP_FLAG 0x00000100 - 0x00000f00 is in use by libmpeg2!

#define DVP_QSCALE_UNKNOWN          0
#define DVP_QSCALE_MPEG1            1
#define DVP_QSCALE_MPEG2            2
#define DVP_QSCALE_H264             3

class CDVDStreamInfo;
class CDVDCodecOption;
class CDVDCodecOptions;

class CDVDVideoCodec
{
public:

  enum VCReturn
  {
    VC_NONE = 0,
    VC_ERROR,           //< an error occurred, no other messages will be returned
    VC_FATAL,           //< non recoverable error
    VC_BUFFER,          //< the decoder needs more data
    VC_PICTURE,         //< the decoder got a picture, call Decode(NULL, 0) again to parse the rest of the data
    VC_FLUSHED,         //< the decoder lost it's state, we need to restart decoding again
    VC_NOBUFFER,        //< last FFmpeg GetBuffer failed
    VC_REOPEN,          //< decoder request to re-open
    VC_EOF,             //< EOF
    VC_HANDBACK         //< Hades: the decoder cannot decode the stream: VideoPlayer gives it, with
                        //< the packets it kept for it, to one that is not the platform's
  };

  explicit CDVDVideoCodec(CProcessInfo &processInfo) : m_processInfo(processInfo) {}
  virtual ~CDVDVideoCodec() = default;

  /**
   * Open the decoder, returns true on success
   * Decoders not capable of running multiple instances should return false in case
   * there is already a instance open
   */
  virtual bool Open(CDVDStreamInfo &hints, CDVDCodecOptions &options) = 0;

  /**
   * Reconfigure the decoder, returns true on success
   * Decoders not capable of running multiple instances may be capable of reconfiguring
   * the running instance. If Reconfigure returns false, player will close / open
   * the decoder
   */
  virtual bool Reconfigure(CDVDStreamInfo &hints)
  {
    return false;
  }

  /**
   * add data, decoder has to consume the entire packet
   * returns true if the packet was consumed or if resubmitting it is useless
   */
  virtual bool AddData(const DemuxPacket &packet) = 0;

  /**
   * Reset the decoder.
   * Should be the same as calling Dispose and Open after each other
   */
  virtual void Reset() = 0;

  /**
   * GetPicture controls decoding. Player calls it on every cycle
   * it can signal a picture, request a buffer, or return none, if nothing applies
   * the data is valid until the next GetPicture return VC_PICTURE
   */
  virtual VCReturn GetPicture(VideoPicture* pVideoPicture) = 0;

  /**
   * will be called by video player indicating the playback speed. see DVD_PLAYSPEED_NORMAL,
   * DVD_PLAYSPEED_PAUSE and friends.
   */
  virtual void SetSpeed(int iSpeed) {}

  /**
   * should return codecs name
   */
  virtual const char* GetName() = 0;

  /**
   * How many packets should player remember, so codec can recover should
   * something cause it to flush outside of players control
   */
  virtual unsigned GetConvergeCount()
  {
    return 0;
  }

  /**
   * Number of references to old pictures that are allowed to be retained when
   * calling decode on the next demux packet
   */
  virtual unsigned GetAllowedReferences() { return 0; }

  /**
   * Hades: the pictures that the renderer may queue beyond GetAllowedReferences() where it maps HDR10
   * by its scene, measured on the queued pictures (videoscreen.hadeshdr10lookahead,
   * VideoRenderers/SceneAhead.h): the decoder keeps that many more for them. 0: none.
   */
  virtual unsigned GetLookAheadReferences() { return 0; }

  /**
   * Hades: the frame rate that the bitstream declares (the timing of an H.264 or HEVC VUI, an
   * MPEG-2 sequence header), 0 when the decoder knows none. A declaration, not a measurement:
   * see CDeclaredFrameRate.
   */
  virtual double GetDeclaredFrameRate() { return 0.0; }

  /**
   * For calculation of dropping requirements player asks for some information.
   * - pts : right after decoder, used to detect gaps (dropped frames in decoder)
   * - droppedFrames : indicates if decoder has dropped a frame
   *                 -1 means that decoder has no info on this.
   * - skippedPics : indicates if postproc has skipped a already decoded picture
   *                 -1 means that decoder has no info on this.
   *
   * If codec does not implement this method, pts of decoded frame at input
   * video player is used. In case decoder does post-proc and de-interlacing there
   * may be quite some frames queued up between exit decoder and entry player.
   */
  virtual bool GetCodecStats(double &pts, int &droppedFrames, int &skippedPics)
  {
    droppedFrames = -1;
    skippedPics = -1;
    return false;
  }

  /**
   * Codec can be informed by player with the following flags:
   *
   * DVD_CODEC_CTRL_NO_POSTPROC :
   *                  if speed is not normal the codec can switch off
   *                  postprocessing and de-interlacing
   *
   * DVD_CODEC_CTRL_HURRY :
   *                  codecs may do postprocessing and de-interlacing.
   *                  If video buffers in RenderManager are about to run dry,
   *                  this is signaled to codec. Codec can wait for post-proc
   *                  to be finished instead of returning empty and getting another
   *                  packet.
   *
   * DVD_CODEC_CTRL_DRAIN :
   *                  instruct decoder to deliver last pictures without requesting
   *                  new packets
   *
   * DVD_CODEC_CTRL_DROP :
   *                  this packet is going to be dropped. decoder is free to use it
   *                  for decoding
   *
   */
  virtual void SetCodecControl(int flags) {}

  /**
   * Re-open the decoder.
   * Decoder request to re-open
   */
  virtual void Reopen() {}

protected:
  CProcessInfo &m_processInfo;
};

// callback interface for ffmpeg hw accelerators
class IHardwareDecoder : public IDVDResourceCounted<IHardwareDecoder>
{
public:
  IHardwareDecoder() = default;
  ~IHardwareDecoder() override = default;
  virtual bool Open(AVCodecContext* avctx, AVCodecContext* mainctx, const enum AVPixelFormat) = 0;
  virtual bool Reuse(AVCodecContext* avctx, const enum AVPixelFormat fmt) { return false; }
  virtual CDVDVideoCodec::VCReturn Decode(AVCodecContext* avctx, AVFrame* frame) = 0;
  virtual bool GetPicture(AVCodecContext* avctx, VideoPicture* picture) = 0;
  virtual CDVDVideoCodec::VCReturn Check(AVCodecContext* avctx) = 0;
  virtual void Reset() {}
  virtual unsigned GetAllowedReferences() { return 0; }
  //! Hades: CDVDVideoCodec::GetLookAheadReferences()
  virtual unsigned GetLookAheadReferences() { return 0; }
  virtual bool CanSkipDeint() {return false; }
  virtual const std::string Name() = 0;
  virtual void SetCodecControl(int flags) {}
};

class ICallbackHWAccel
{
public:
  virtual ~ICallbackHWAccel() = default;
  virtual IHardwareDecoder* GetHWAccel() = 0;
  virtual bool GetPictureCommon(VideoPicture* pVideoPicture) = 0;
};
