/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDVideoCodec.h"
#include "DVDVideoPP.h"
#include "DVPairingTime.h"
#include "DrainRestart.h"
#include "HdrStaticMetadata.h"
#include "cores/VideoPlayer/DVDCodecs/DVDCodecs.h"
#include "cores/VideoPlayer/DVDStreamInfo.h"
#include "cores/VideoPlayer/MultiviewChoice.h"
#include "utils/HDR10PlusVsif.h"
#include "utils/SideData.h"

#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#ifdef HAVE_DVBRIDGE
#include <deque>
struct dvbridge_fel;
struct dvbridge_hdr10plus_scene;
#endif

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/dovi_meta.h>
#include <libswscale/swscale.h>
}

class CMultiviewPacker;
class CVideoBufferPoolFFmpeg;

class CDVDVideoCodecFFmpeg : public CDVDVideoCodec, public ICallbackHWAccel
{
public:
  explicit CDVDVideoCodecFFmpeg(CProcessInfo &processInfo);
  ~CDVDVideoCodecFFmpeg() override;
  bool Open(CDVDStreamInfo &hints, CDVDCodecOptions &options) override;
  bool AddData(const DemuxPacket &packet) override;
  void Reset() override;
  void Reopen() override;
  CDVDVideoCodec::VCReturn GetPicture(VideoPicture* pVideoPicture) override;
  const char* GetName() override { return m_name.c_str(); }; // m_name is never changed after open
  unsigned GetConvergeCount() override;
  unsigned GetAllowedReferences() override;
  unsigned GetLookAheadReferences() override;
  double GetDeclaredFrameRate() override;
  bool GetCodecStats(double &pts, int &droppedFrames, int &skippedPics) override;
  void SetCodecControl(int flags) override;

  IHardwareDecoder* GetHWAccel() override;
  bool GetPictureCommon(VideoPicture* pVideoPicture) override;
#ifdef HAVE_DVBRIDGE
  bool NeedsDVEnhancement() const
  {
    // (Hades: not where it is measured in place of its own metadata, OutputChoice::MEASURED)
    return (m_dvNativeOutput || m_dvConvert) && m_hints.dovi.dv_profile == 7 &&
           m_hints.dovi.el_present_flag && !m_dvMeasuredInPlace;
  }
#endif

protected:
  CDVDVideoCodec::VCReturn GetBasePicture(VideoPicture* picture);
  //! Hades: a packet to the decoder (and the enhancement layer), as AddData() gives each one, also one
  //! given again after a drain; true when the decoder did not take it (it is to be sent again)
  bool SendPacket(AVPacket* packet, const CDrainRestart::Info& info);
  //! Hades: the decoder starts again at the last random-access point after a drain (CDrainRestart)
  void RestartAfterDrain();
  //! Hades: Reset() of the decoder's own, within the stream (after a drain, at the end of the stream, when the
  //! hardware decoder flushed): the pictures after it are of the same video (VideoPicture::doviVideo)
  void ResetWithin();
  //! Hades: an HEVC stream that goes on after its decoder was drained in the middle of it
  CDrainRestart m_drainRestart;
  //! Hades: pictures decoded and left out, not presented (VideoPicture::decodeOnly)
  uint64_t m_decodeOnlyLeftOut{0};
  //! Hades: HDR10+ across pictures without metadata of their own
  KODI::UTILS::HDR10PLUS::CGap m_hdr10PlusGap;
  //! Hades: ... and its metadata for a mapping of the picture to the display (VideoPicture::hdr10PlusDynamic)
  KODI::UTILS::HDR10PLUS::CMetadataHold m_hdr10PlusHold;
  //! Hades: the HDR10 static metadata that the stream carried in band, for its pictures that come
  //! without it (HdrStaticMetadata.h); kept when the decoder of the same stream is reset or opened
  //! again (Reopen())
  VIDEOPLAYER::HDR_STATIC::CInBandHdrMetadata m_inBandHdr;
#ifdef HAVE_DVBRIDGE
  std::shared_ptr<dvbridge_fel> m_dvFel;
  std::deque<std::shared_ptr<VideoPicture>> m_dvPending;
  bool m_dvFailed{false};
  unsigned int m_dvWithoutLayer{0}; //!< base pictures gone out without the enhancement layer
  unsigned int m_dvResyncs{0}; //!< enhancement layer resynchronizations of this stream
  bool m_dvLayerEnded{false}; //!< the enhancement layer ended before the base layer
  bool m_dvOrderLogged{false};
  unsigned int m_dvLatePlaces{0}; //!< Hades: dvbridge_fel_late(): the places it knew when logged
  bool m_dvOrdinary{false}; //!< RPU missing: ordinary output until the metadata is back
  unsigned int m_dvMissingRpu{0}; //!< consecutive DV pictures without their RPU
  bool m_dvRpuRead{false}; //!< Hades: an RPU was read since the stream opened (BaseLayerNeverShown())
  //! Hades: of a stream whose base layer is never shown, the metadata of the last picture that had
  //! its own, and those that its pictures get where theirs have been missing for a while
  CDVMetadataBuffer m_dvLastOwn;
  CDVMetadataBuffer m_dvWithoutOwn;
  void ComposeWithoutOwnMetadata(VideoPicture* picture);
  unsigned int m_dvPresentRpu{0}; //!< consecutive DV pictures with their RPU, while ordinary
  unsigned int m_dvRpuBack{48}; //!< pictures with their RPU needed to return to native output
  unsigned int m_dvRpuReturns{0}; //!< returns to native output after the RPU was missing
  //! Hades: no return since a reset that found the stream ordinary (DVBRIDGE::RpuBackNeeded())
  bool m_dvBackAfterReset{false};
  unsigned int m_dvLate{0}; //!< base pictures whose enhancement picture was late or missing
  unsigned int m_dvLateInRow{0}; //!< the same, in a row
  //! what the player had taken off the times of the last packet, when one has come since the
  //! last reset; and how often that has changed (never 0)
  double m_dvPtsOffset{0};
  bool m_dvPtsOffsetKnown{false};
  uintptr_t m_dvEpoch{1};
  //! Hades: the times that the pictures of the two layers are paired by
  CDVPairingTime m_dvPairing;
  //! Hades: the video the pictures are of (VideoPicture::doviVideo): DVBRIDGE::VideoNumber() when the first
  //! packet came after the decoder was opened or reset by the player (m_dvVideoTaken)
  unsigned int m_dvVideo{0};
  bool m_dvVideoTaken{false};
  bool m_dvSoftware{false}; //!< the base layer is decoded in software: no enhancement layer
  //! Hades: the pictures that the processor decodes go to the bridge from the renderer's planes
  //! (DVBRIDGE::CpuPicturesEligible(), VideoPicture::doviFromCpu)
  bool m_dvCpuPictures{false};
  unsigned int m_dvPaired{0}; //!< base pictures paired with their enhancement picture
  unsigned int m_dvLayerRpu{0}; //!< of them, those that took the RPU of that picture, another one
  unsigned int m_dvLayerOwnRpu{0}; //!< of them, those whose enhancement picture had its own RPU
  unsigned int m_dvLayerNoRpu{0}; //!< ... and those where only the base picture had its own
  unsigned int m_dvUnpaired{0}; //!< base pictures that went out without their enhancement picture
  //! Hades: base pictures in a row whose enhancement picture was not decoded, its RPU saying that
  //! the layer carries no residual (MEL); and whether that was logged for this stream
  unsigned int m_dvNotDecoded{0};
  bool m_dvNotDecodedLogged{false};
  unsigned int m_dvDecodedAgain{0}; //!< times the layer was decoded again after that
  //! Hades: the VAAPI device context that the enhancement module of this stream was given last,
  //! and its display (compared, never used), for the log: how often the base decoder is on
  //! another one (NoteDVDevice())
  const dvbridge_fel* m_dvDeviceOf{nullptr};
  const void* m_dvDevice{nullptr};
  const void* m_dvDisplay{nullptr};
  unsigned int m_dvDevices{0};
  void NoteDVDevice(const AVBufferRef* device);
  void UseLayerDVMetadata(VideoPicture& base, const AVFrame* enhancement, bool decoded = true);
  void ResyncDVEnhancement(const char* reason);
  //! Hades: a run of base pictures gone out without their enhancement picture (m_dvWithoutLayer),
  //! from when (m_dvWithoutFrom, the time of its first picture), why (m_dvWithoutRun: what was so
  //! then; m_dvWithoutWhy: what the layer last started, or was reset, for), ended by until: logged
  void LogWithoutLayer(const char* until);
  int64_t m_dvWithoutFrom{AV_NOPTS_VALUE};
  std::string m_dvWithoutRun;
  std::string m_dvWithoutWhy;
  unsigned int m_dvWithoutLogs{0};
  CDVDVideoCodec::VCReturn GetPairedPicture(VideoPicture* picture);
  void CheckNativeDVPicture(VideoPicture* picture);
  bool m_dvNativeOutput{false};
  //! Hades: the stream is reconstructed and sent as HDR10 where it is not sent natively
  bool m_dvConvert{false};
  //! Hades: ... and mapped to SDR, the output taking no HDR10 (VideoPicture::doviConvertSdr)
  //! Hades: the output's refusal of HDR10 for this stream was taken (GetPicture())
  bool m_dvHdr10RefusedSeen = false;
  bool m_dvConvertSdr{false};
  //! Hades: the user chose another output than native for the video (VideoPicture::doviNoNative)
  bool m_dvNoNative{false};
  //! Hades: ... because the profile of the stream is not sent natively (DVBRIDGE::NativeProfile())
  bool m_dvProfileNotNative{false};
  //! Hades: the user chose to send the video as SDR (VideoPicture::hdrAsSdrChosen)
  bool m_hdrAsSdrChosen{false};
  //! Hades: whether the pictures of this stream come from VAAPI was told (DVBRIDGE::DecoderTook())
  bool m_dvDecoderTold{false};
  //! Hades: a base layer in HLG (profile 8.4): whether its picture's RPU declares its HDR picture in
  //! SMPTE ST 2084 (DVBRIDGE::BaseLayerComposable()) sets VideoPicture::doviBaseRefused; what the RPU
  //! declares was told (m_dvBaseTold), and what (m_dvBaseDeclaredPq)
  void CheckDVBaseLayer(VideoPicture* picture,
                        const AVDOVIRpuDataHeader& header,
                        const AVDOVIColorMetadata& color);
  bool m_dvBaseTold{false};
  bool m_dvBaseDeclaredPq{false};
  //! Hades: the Dolby Vision of the stream is made from its HDR10+ metadata
  //! (CDVDStreamInfo::doviFromHdr10Plus), picture by picture (MakeHdr10PlusMetadata()), with what is
  //! kept of the scene (dvbridge_hdr10plus_next())
  bool m_dvFromHdr10Plus{false};
  //! Hades: ... whose pictures without HDR10+ statistics of their own are measured by the window
  //! system (CDVHdr10PlusFill; advancedsettings.xml <video><dvhdr10plusfill>, on by default)
  bool m_dvHdr10PlusFill{false};
  dvbridge_hdr10plus_scene* m_dvHdr10PlusScene{nullptr};
  void MakeHdr10PlusMetadata(VideoPicture* picture);
  //! Hades: HDR10 measured as Dolby Vision (CDVDStreamInfo::doviMeasured): the metadata that each
  //! picture carries until the window system measures it (dvbridge_measured_placeholder()), made once
  bool m_dvMeasured{false};
  //! Hades: ... of an HLG stream (CDVDStreamInfo::doviFromHlg, HLG as Dolby Vision): its pictures
  //! go
  //! to the bridge as HLG to be converted to PQ (VideoPicture::doviBaseTransfer), their metadata
  //! are those of a source of 1000 cd/m2 (dvbridge_measured_placeholder_hlg()) until measured;
  //! where
  //! native output is not had they are given back as the HLG pictures they are
  bool m_dvHlg{false};
  //! Hades: ... in place of the stream's own Dolby Vision metadata, as the user chose for the video
  //! (DVBRIDGE::OutputChoice::MEASURED): its RPU and its enhancement layer are left aside
  bool m_dvMeasuredInPlace{false};
  //! ... and it was said that it cannot be (MakeMeasuredMetadata())
  bool m_dvMeasuredPlaceholderTold{false};
  std::vector<uint8_t> m_dvMeasuredPlaceholder;
  void MakeMeasuredMetadata(VideoPicture* picture);
#endif
  void Dispose();
  CDVDVideoCodec::VCReturn HandleHwFatal();
  bool OpenWithoutMultiview(CDVDStreamInfo& hints,
                            CDVDCodecOptions& options,
                            int decoderState,
                            const char* reason);
  int ReceiveMultiviewFrame(int result);
  CDVDVideoCodec::VCReturn LeaveMultiview();
  //! Hades: a view that NVDEC decoded copied from the card into memory (m_pDecodedFrame)
  bool DownloadView();
  //! Hades: NVDEC given up for both views: they are decoded by the processor from then on
  CDVDVideoCodec::VCReturn LeaveNvdec(const char* reason);
  //! Hades: what a picture of the decoder of both views says of its base view
  //! (KODI::MULTIVIEW::HybridSaw()); false where the stream is to be opened again (LeaveHybrid())
  bool HybridSaw(const AVFrame* frame);
  //! Hades: whether the graphics card's decoder can be had for the base view of a stream whose two
  //! views the processor alone did not decode in time (KODI::MULTIVIEW::HybridBaseForTwoViews(),
  //! and a VAAPI device of the display)
  KODI::MULTIVIEW::HybridBase HybridWouldBe() const;
  //! Hades: the graphics card's decoder of the base view given up after its pictures were used:
  //! the stream is opened again, both views decoded by the processor
  CDVDVideoCodec::VCReturn LeaveHybrid();
  //! Hades: the name of the decoder of both views of the stream, for the log
  const char* MultiviewDecoderName() const;
  static enum AVPixelFormat GetFormat(struct AVCodecContext * avctx, const AVPixelFormat * fmt);

  int  FilterOpen(const std::string& filters, bool scale);
  void FilterClose();
  CDVDVideoCodec::VCReturn FilterProcess(AVFrame* frame);
  void SetFilters();
  void UpdateName();
  bool SetPictureParams(VideoPicture* pVideoPicture);

  bool HasHardware() { return m_pHardware != nullptr; }
  void SetHardware(IHardwareDecoder *hardware);

  AVFrame* m_pFrame = nullptr;;
  AVFrame* m_pDecodedFrame = nullptr;;
  AVCodecContext* m_pCodecContext = nullptr;;
  std::shared_ptr<CVideoBufferPoolFFmpeg> m_videoBufferPool;

  std::string m_filters;
  std::string m_filters_next;
  AVFilterGraph* m_pFilterGraph = nullptr;
  AVFilterContext* m_pFilterIn = nullptr;
  AVFilterContext* m_pFilterOut = nullptr;;
  AVFrame* m_pFilterFrame = nullptr;;
  bool m_filterEof = false;
  //! Hades: the graph is the one of a film in its fields (FieldCadence.h): what comes out of it is
  //! a picture of the film (DVP_FLAG_FILM); and how many frames went in, and pictures out, since
  //! it was set up (said in the log when it closes)
  bool m_filmGraph = false;
  uint64_t m_filmIn = 0;
  uint64_t m_filmOut = 0;
  //! ... whether its cadence holds (WatchFilmCadence()): the watch, the luma of the frame before
  std::unique_ptr<KODI::FIELDCADENCE::CCadenceWatch> m_filmWatch;
  std::vector<uint8_t> m_filmBefore;
  int m_filmWatchLines = 0;
  void WatchFilmCadence(const AVFrame& frame);
  bool m_eof = false;

  std::unique_ptr<IDVDVideoPP> m_postProc;

  int m_iPictureWidth = 0;
  int m_iPictureHeight = 0;
  int m_iScreenWidth = 0;
  int m_iScreenHeight = 0;
  int m_iOrientation = 0;// orientation of the video in degrees counter clockwise

  std::string m_name;
  int m_decoderState;
  int m_hwFailedCount = 0;
  IHardwareDecoder *m_pHardware = nullptr;
  int m_iLastKeyframe = 0;
  double m_dts = DVD_NOPTS_VALUE;
  bool m_started = false;
  bool m_startedInput = false;
  std::vector<AVPixelFormat> m_formats;
  double m_decoderPts = DVD_NOPTS_VALUE;
  int m_skippedDeint = 0;
  int m_droppedFrames = 0;
  bool m_requestSkipDeint = false;
  int m_codecControlFlags = 0;
  bool m_interlaced = false;
  double m_DAR = 1.0;
  CDVDStreamInfo m_hints;
  CDVDCodecOptions m_options;
  bool m_exportDoviRpu = false;
  std::map<int64_t, std::vector<uint8_t>> m_av1DoviRpus; // by packet pts
  //! Hades: Player.Process(video.sidedata), made only while something reads it (utils/SideData.h):
  //! the picture's payloads, and the last that was carried (what a picture without one holds)
  std::shared_ptr<const KODI::UTILS::SIDEDATA::Snapshot> BuildSideData(const VideoPicture& picture);
  std::shared_ptr<const KODI::UTILS::SIDEDATA::Snapshot> m_sideDataLast;
  std::map<int64_t, std::vector<uint8_t>>
      m_av1SideRpus; // the T.35 of the Dolby Vision RPU, by packet pts

  //! Hades: while the two views of a stream that codes its eyes as two views (H.264 MVC) come
  //! from the decoder of both views, what makes one picture of them (see KODI::MULTIVIEW)
  std::shared_ptr<CMultiviewPacker> m_multiview;
  //! ... and that this decoder could not be had for the stream, or was given up: its base view
  //! is decoded as any other stream. It outlives Dispose(), as the state of the decoder does.
  bool m_multiviewFailed = false;
  //! Hades: both views of MV-HEVC are decoded by NVIDIA's decoder (KODI::MULTIVIEW::Nvdec), the
  //! views copied from the card (DownloadView(), m_viewDownload); FFmpeg no longer offered it
  //! (GetFormat()); it failed for this stream, which outlives Dispose() as m_multiviewFailed does
  bool m_multiviewNvdec = false;
  //! Hades: the stream whose two views the processor did not decode in time while its file plays
  //! (KODI::MULTIVIEW::SlowStream): asked when the stream opens, kept when it is given up so
  static bool StillSlow(const CDVDStreamInfo& hints);
  static void KeepSlow(const CDVDStreamInfo& hints);
  //! Hades: ... and what the graphics card's decoder for the base view and the processor alone took
  //! for a stream that did not keep up (KODI::MULTIVIEW::AfterSlow()), kept the same way
  static std::optional<KODI::MULTIVIEW::HybridTimes> KeptHybrid(const CDVDStreamInfo& hints);
  static void KeepHybrid(const CDVDStreamInfo& hints, const KODI::MULTIVIEW::HybridTimes& times);
  //! Hades: the time spent in the decoder of both views that the processor runs since the last
  //! picture of two views (CMultiviewPacker::Paced())
  std::chrono::steady_clock::duration m_multiviewBusy{};
  //! Hades: ... the time that copying its views from the graphics card took since then
  std::chrono::steady_clock::duration m_multiviewCopy{};
  //! Hades: ... and when that picture went out; none after a seek
  std::chrono::steady_clock::time_point m_multiviewLast{};
  int64_t m_multiviewLastPts{AV_NOPTS_VALUE};
  //! Hades: what was last said to hold the playback back (CDataCacheCore::SetVideoViewsHeldBy())
  KODI::MULTIVIEW::HeldBy m_multiviewHeldTold{KODI::MULTIVIEW::HeldBy::NOTHING};
  bool m_multiviewNvdecLost = false;
  bool m_multiviewNvdecFailed = false;
  AVFrame* m_viewDownload = nullptr;
  //! Hades: the base view of MV-HEVC by the graphics card's own decoder (VAAPI), the second by
  //! the processor (KODI::MULTIVIEW::HybridBase); what its pictures said so far; that it was given
  //! up after use (LeaveHybrid()), and why; given up for this stream, which outlives Dispose() as
  //! m_multiviewNvdecFailed does
  bool m_multiviewHybrid = false;
  KODI::MULTIVIEW::HybridState m_hybridState;
  bool m_multiviewHybridLost = false;
  std::string m_multiviewHybridWhy;
  bool m_multiviewHybridFailed = false;
  //! Hades: what is known of this stream with that decoder and without, where it did not keep up
  //! (KODI::MULTIVIEW::AfterSlow()); it outlives Dispose() too
  KODI::MULTIVIEW::HybridTimes m_hybridTimes;

  struct CDropControl
  {
    CDropControl();
    void Reset(bool init);
    void Process(int64_t pts, bool drop);

    int64_t m_lastPTS;
    int64_t m_diffPTS;
    int m_count;
    enum
    {
      INIT,
      VALID
    } m_state;
  } m_dropCtrl;
};
