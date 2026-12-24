/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "BlurayOffsetMetadata.h"
#include "DVDDemux.h"
#include "DemuxReadStall.h"
#ifdef HAVE_DVBRIDGE
#include "DVLayerMerge.h"
#include "MatroskaEditions.h"
#include "cores/VideoPlayer/TimelineScan.h"
#endif
#include "cores/VideoPlayer/MultiviewChoice.h"
#include "cores/VideoPlayer/PlayFromPicture.h"
#include "threads/CriticalSection.h"
#include "threads/SystemClock.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

extern "C" {
#include <libavformat/avformat.h>
}

class CDVDDemuxFFmpeg;
class CDVDInputStream;
namespace KODI::FIELDCADENCE
{
class CProbe;
}
class CDVDInputStreamBluray;
class CURL;
struct ChapterFFmpeg;

enum class TRANSPORT_STREAM_STATE
{
  NONE,
  READY,
  NOTREADY,
};

class CDemuxStreamVideoFFmpeg : public CDemuxStreamVideo
{
public:
  explicit CDemuxStreamVideoFFmpeg(AVStream* stream) : m_stream(stream) {}
  std::string GetStreamName() override;

  std::string m_description;
protected:
  AVStream* m_stream = nullptr;
};

class CDemuxStreamAudioFFmpeg : public CDemuxStreamAudio
{
public:
  explicit CDemuxStreamAudioFFmpeg(AVStream* stream) : m_stream(stream) {}
  std::string GetStreamName() override;

  std::string m_description;
protected:
  CDVDDemuxFFmpeg* m_parent;
  AVStream* m_stream  = nullptr;
};

class CDemuxStreamSubtitleFFmpeg
  : public CDemuxStreamSubtitle
{
public:
  explicit CDemuxStreamSubtitleFFmpeg(AVStream* stream) : m_stream(stream) {}
  std::string GetStreamName() override;

  std::string m_description;
  std::optional<unsigned int> m_offsetSequence;

protected:
  CDVDDemuxFFmpeg* m_parent;
  AVStream* m_stream = nullptr;
};

class CDemuxParserFFmpeg
{
public:
  ~CDemuxParserFFmpeg();
  AVCodecParserContext* m_parserCtx = nullptr;
  AVCodecContext* m_codecCtx = nullptr;
};

#define FFMPEG_DVDNAV_BUFFER_SIZE 2048  // for dvd's

struct StereoModeConversionMap;

class CDVDDemuxFFmpeg : public CDVDDemux
{
public:
  CDVDDemuxFFmpeg();
  ~CDVDDemuxFFmpeg() override;

  bool Open(const std::shared_ptr<CDVDInputStream>& pInput, bool fileinfo);
  void Dispose();
  bool Reset() override ;
  void Flush() override;
  void Abort() override;
  void SetSpeed(int iSpeed) override;
  std::string GetFileName() override;

  DemuxPacket* Read() override;
  DemuxPacket* ReadInternal(bool keep);

  bool SeekTime(double time, bool backwards = false, double* startpts = NULL) override;
  bool CanSeek() override;
  bool SeekByte(int64_t pos);
  //! Hades: a seek in time within the bytes [first, end) of the file (end -1: to its end), for a file whose
  //! times start again (KODI::VIDEOPLAYER::TIMELINE_MAP); the time is the demuxer's, as SeekTime()
  bool SeekTimeWithin(double time, int64_t first, int64_t end, double* startpts);
  //! Hades: the key frames around a time (as SeekTime()'s), from the index of a Matroska or MP4 file;
  //! nothing is read or sought. False where it is not known
  bool KeyFramesAround(double time, KODI::VIDEOPLAYER::PLAY_FROM_PICTURE::KeyFrames& keys);
  //! Hades: the position in the file of the last packet read, or -1
  int64_t LastPacketPosition() const { return m_lastPacketPos; }
  //! Hades: the jumps of the times of the file found when it was opened, in its order (ScanTimeline()),
  //! on the demuxer's time; only once TimelineReady()
  std::vector<KODI::VIDEOPLAYER::TIMELINE_MAP::Jump> TimelineJumps();
  //! Hades: the demuxer's time has its origin (a transport stream: after its first packets), and the scan of
  //! an internet source, in the background, has ended
  bool TimelineReady() const
  {
    return (!m_checkTransportStream || m_startTime != 0.0) && !m_timelinePending;
  }
  //! Hades: what ScanTimeline() found
  struct TimelineScanOutcome
  {
    std::vector<KODI::VIDEOPLAYER::TIMELINE_MAP::Jump> jumps;
    std::optional<double> span; //!< the time between the first and the last timestamps (DVD time)
    int reads = 0;
    bool complete = true;
    bool opened = false;
  };
  //! Hades: a transport stream with jumps reads its first packets for the origin of its times, as
  //! SeekTime() does, so that TimelineJumps() is known before a seek at the start of playback
  void PrepareTimeline();
  //! Hades: the scan of an internet source, in the background, is waited for, up to the end of its time (a seek
  //! needs its parts)
  void WaitTimelineScan();
  int GetStreamLength() override;
  //! Hades: the length of the parts of the file less also \p found, the sum of the jumps of its times that
  //! playback met and ScanTimeline() did not find (DVD time); GetStreamLength() where the length of the file is
  //! not the time between its first and last timestamps
  int TimelineLength(double found);
  CDemuxStream* GetStream(int iStreamId) const override;
  std::vector<CDemuxStream*> GetStreams() const override;
  int GetNrOfStreams() const override;
  int GetPrograms(std::vector<ProgramInfo>& programs) override;
  void SetProgram(int progId) override;

  bool SeekChapter(int chapter, double* startpts = NULL) override;
  int GetChapterCount() override;
  int GetChapter() override;
  void GetChapterName(std::string& strChapterName, int chapterIdx=-1) override;
  std::chrono::milliseconds GetChapterPos(int chapterIdx = -1) override;
  std::string GetStreamCodecName(int iStreamId) override;

  bool IsStreaming() const override;
  bool ReportsKeyFrames() const override { return true; }

#ifdef HAVE_DVBRIDGE
  void DVOutputChoiceChanged() override;
  int GetPreferredVideoStream() const override { return m_preferredVideo; }
#endif

  //! After a null Read(), distinguish the demuxer's normal end from a read failure.
  bool ReadEnded();

  bool Aborted();

  /*!
   * \brief Hades: a check that the demuxer asks, with every read and seek of its input, whether
   *        what it reads for is not wanted any more (a library scan or a loader of the lists that
   *        is stopped, Kodi closing). When it answers true the demuxer is aborted as by Abort(),
   *        the open or the read returns, and Read() answers null. Set before Open(): the open
   *        reads too. The check is called from the thread that reads, and must be cheap.
   */
  void SetCancelCheck(std::function<bool()> check) { m_cancelCheck = std::move(check); }

  /*!
   * \brief Hades: around each read of the input by libavformat (dvd_file_read()). The time that a
   *        read of a local file waits for its drive, or a read of a file on a network path for its
   *        source, does not count against m_timeout, which would end the video with the data back
   *        (DemuxReadStall.h).
   */
  void InputReadBegins();
  void InputReadEnded();

  /*!
   * \brief The plane offset metadata an H.264 MVC stream carries in its dependent view,
   *        for placing subtitles in depth. Null until such a stream has been added; the
   *        store then lives as long as the demuxer, so a holder keeps receiving updates
   *        across a stream rebuild.
   */
  const std::shared_ptr<KODI::VIDEO::BLURAY::COffsetMetadataStore>& GetOffsetMetadata() const
  {
    return m_offsetMetadata;
  }

  /*!
   * \brief Hades: the editions of a Matroska file and their chapters, as FFmpeg's matroska demuxer
   *        exports them (ffmpeg-9940); empty for any other file.
   */
  const MKV_EDITIONS::File& GetMatroskaEditions() const { return m_mkvEditions; }

  /*!
   * \brief Hades: what a search for the subtitle lines stored before where a seek reads again
   *        (SubtitleSeekSearch.h) needs of a subtitle stream of a Matroska file
   */
  struct MatroskaStream
  {
    unsigned index = 0; //!< FFmpeg's stream
    unsigned trackStreams = 0; //!< the streams FFmpeg made of the file's tracks
    int timeBaseNum = 0;
    int timeBaseDen = 0;
    double startTime = 0.0; //!< s, as ConvertTimestamp() takes it off
  };
  /*!
   * \return false if streamId is not a subtitle stream of a Matroska file read as one (not a
   *         transport stream, no menus of an input stream)
   */
  bool GetMatroskaStream(int streamId, MatroskaStream& out);

  /*!
   * \brief Hades: the chapter list becomes that of an edition of the file (MKV_EDITIONS::
   *        EditionChapters(): in file time, its enabled chapters that are not hidden), for the
   *        edition chosen before playback. Not called otherwise: the list is the file's, as always.
   */
  void UseEditionChapters(size_t index);

  AVFormatContext* m_pFormatContext;

#ifdef HAVE_LIBBLURAY
  /*!
   * \brief Hades: whether the packets of a Blu-ray playlist played directly go on the timeline of
   *        the playlist (BlurayTitleTime.h), as they do by default. Set before Open(): off for the
   *        base view of a 3D disc, whose dependent view is matched to it on the clip's timeline.
   *        With the disc's menus, the input keeps the streams at a seamless join only where it is
   *        on (CDVDInputStreamBluray::SetTimelineReader(), BlurayJoin.h).
   */
  void SetBlurayTitleTime(bool on) { m_blurayTitleTimeWanted = on; }
#endif
  std::shared_ptr<CDVDInputStream> m_pInput;

protected:
  MKV_EDITIONS::File m_mkvEditions;

  friend class CDemuxStreamAudioFFmpeg;
  friend class CDemuxStreamVideoFFmpeg;
  friend class CDemuxStreamSubtitleFFmpeg;

  CDemuxStream* AddStream(int streamIdx);
  void AddStream(int streamIdx, CDemuxStream* stream);
  void CreateStreams(unsigned int program = UINT_MAX);
  void DisposeStreams();
  void ParsePacket(AVPacket* pkt);
  void SaveProbedStreamParameters();
  void RestoreProbedStreamParameters();
  void ClearProbedStreamParameters();
  TRANSPORT_STREAM_STATE TransportStreamAudioState();
  TRANSPORT_STREAM_STATE TransportStreamVideoState();
  bool IsTransportStreamReady();
  void ResetVideoStreams();
  void FlushInputSeek();
  AVDictionary* GetFFMpegOptionsFromInput();
  double ConvertTimestamp(int64_t pts, int den, int num);
#ifdef HAVE_LIBBLURAY
  //! Hades: a packet of a playlist played directly, on the playlist's timeline (BlurayTitleTime.h)
  void ConvertBlurayTimestamps(DemuxPacket* packet, const AVStream* stream);
  //! Hades: a packet of the primary video presented before the IN time of its play item, which
  //! libbluray gave for the pictures after it, is decoded and not presented (BlurayPreroll.h)
  void MarkBlurayPreroll(DemuxPacket* packet, const AVStream* stream);
  //! Hades: the time of a packet of a Blu-ray on the title's timeline, from the play item it was
  //! read in, whatever timeline the packet is on (DemuxPacket::titleShift)
  void SetBlurayTitleShift(DemuxPacket* packet, const AVStream* stream);
  //! Hades: what FFmpeg is told of the streams of a Blu-ray before avformat_find_stream_info(), so
  //! that its analysis reads less of the disc (BlurayAnalysis.h)
  void TellBlurayStreams();
#endif
  bool IsProgramChange();
  unsigned int HLSSelectProgram();

  std::string GetStereoModeFromMetadata(AVDictionary* pMetadata);
  void ConfigureOffsetMetadata(const AVStream* pStream, const CDemuxStreamVideo* stream);
  void ReadOffsetMetadata(const DemuxPacket& packet);
  void ResetOffsetMetadata();
  //! Hades: whether a track of two views is decoded as such (KODI::MULTIVIEW::TwoViews()), said in
  //! the log; inBand: its private data has just been given the parameter sets of its second view
  //! that its packets carry (LookForSecondViewSets())
  void ChooseTwoViews(AVStream* pStream, CDemuxStreamVideo* st, bool inBand);
  //! Hades: a packet of the MV-HEVC track whose parameter sets of the second view are looked for in
  //! its packets (KODI::MULTIVIEW::LookInPacket()): where they come before the first picture of that
  //! view, the track is opened again as one of two views
  void LookForSecondViewSets(CDemuxStream* stream, const DemuxPacket& packet);
  std::string ConvertCodecToInternalStereoMode(const std::string& mode, const StereoModeConversionMap* conversionMap);

  void GetL16Parameters(int& channels, int& samplerate);
  double SelectAspect(AVStream* st, bool& forced);

  StreamHdrType DetermineHdrType(AVStream* pStream);
  //! Hades: a HEVC stream whose VUI says PQ or HLG where its container says another transfer is
  //! taken with the colour its decoder gives its pictures
  void TakeDecoderColour(AVStream* pStream);

  CCriticalSection m_critSection;
  std::map<int, CDemuxStream*> m_streams;
  std::map<int, std::unique_ptr<CDemuxParserFFmpeg>> m_parsers;

  AVIOContext* m_ioContext;

  double   m_currentPts; // used for stream length estimation
  bool     m_bMatroska;
  bool     m_bAVI;
  bool     m_bSup;
  int      m_speed;
  unsigned int m_program;
  unsigned int m_streamsInProgram;
  unsigned int m_newProgram;
  unsigned int m_initialProgramNumber;
  int m_seekStream;

  // An MVC remux carries the disc's plane offsets in the dependent view's SEI, inside
  // the same length-prefixed access units as the base view
  std::shared_ptr<KODI::VIDEO::BLURAY::COffsetMetadataStore> m_offsetMetadata;
  int m_offsetStreamIndex{-1};
  //! Hades: the search for the parameter sets of the second view of an MV-HEVC track in its packets,
  //! while one goes on, and the FFmpeg index of that track
  std::optional<KODI::MULTIVIEW::InBandSearch> m_inBandSearch;
  int m_inBandStream{-1};
  unsigned int m_offsetNalLengthSize{0};
  double m_offsetFrameDuration{0.0};
  unsigned int m_offsetAccessUnitsWithout{0};
  bool m_loggedOffsetMetadata{false};
  bool m_loggedOffsetMetadataMissing{false};

  XbmcThreads::EndTime<> m_timeout;
  //! Hades: Abort() was called; Aborted() answers true from then on, whatever sets m_timeout
  std::atomic<bool> m_abortRequested{false};
  //! Hades: SetCancelCheck()
  std::function<bool()> m_cancelCheck;
  //! Hades: InputReadBegins() and InputReadEnded()
  bool m_inputLocalFile{false};
  bool m_inputReadsWait{false};
  CDemuxReadStall m_readStall;
  std::optional<std::chrono::steady_clock::time_point> m_readStallToldAt;
  unsigned int m_readStallsUntold{0};

  // Due to limitations of ffmpeg, we only can detect a program change
  // with a packet. This struct saves the packet for the next read and
  // signals STREAMCHANGE to player
  struct
  {
    AVPacket pkt;       // packet ffmpeg returned
    int      result;    // result from av_read_packet
  }m_pkt;

  //! \brief av_read_frame(), with the two tracks of a Dolby Vision stream joined
  int ReadFrame(AVPacket* packet);
  //! Hades: packets read ahead at Open() to tell soft telecine in the MPEG-2 video of a file
  //! (PrefetchForSoftTelecine()); ReadFrame() gives them first, as if they had not been read
  std::deque<AVPacket*> m_prefetched;
  void PrefetchForSoftTelecine();
  //! Hades: a HEVC stream whose VUI has frame_field_info_present_flag is progressive where the
  //! picture timing of its first access units says so (PROGRESSIVE_VIDEO::CPictureTimingProof),
  //! read with what was read ahead already
  void PrefetchForPictureTiming();
  //! Hades: a DVD title that was read before it was played (CDiscSoftTelecineScan): what the stream
  //! says of itself changes as the title does
  void ApplyDiscSoftTelecine(CDemuxStream* stream);
  //! Hades: a film in the fields of interlaced video, decoded before playback (FieldCadence.h)
  void PrefetchForFieldCadence(CDemuxStreamVideo& video,
                               int index,
                               KODI::FIELDCADENCE::CProbe* fields,
                               bool rateOfFields);
  static bool FilmCadenceWanted();
  static bool ApplyFilmCadence(CDemuxStreamVideo& video,
                               KODI::FIELDCADENCE::Cadence cadence,
                               int codedRate,
                               int codedScale);
  unsigned int m_discSoftTelecineGeneration = 0xFFFFFFFFu;
  struct
  {
    bool saved = false;
    int fpsRate = 0;
    int fpsScale = 0;
    bool interlaced = false;
  } m_discStream;
  void ClearPrefetched();
  //! Hades: says that the source of the file stopped delivering data (ReadInternal())
  void LogReadTimeout() const;
#ifdef HAVE_DVBRIDGE
  // Dolby Vision in two video tracks (see CDVLayerMerge): the streams of the two layers, or -1
  int m_dvBaseIndex = -1;
  int m_dvEnhancementIndex = -1;
  AVDOVIDecoderConfigurationRecord m_dvRecord{}; //!< of the stream that the two tracks become
  uint64_t m_dvReported = 0; //!< access units counted in the last line of the log
  CDVLayerMerge m_dvMerge;
  //! the packet that was read last had the time of its enhancement access unit checked
  bool m_dvLayerChecked{false};
  //! the pair is one by what the container says, or by what its packets said (Layers::verified)
  bool m_dvVerified{true};
  void FindDVLayers();
  void KeepDVLayers();
  void ReportDVLayers();
  //! Hades: the offset of the decoding times of the two tracks that the join learned
  //! (CDVLayerMerge::CONFIRM), in the log once it is not 0 and when it changes, a few times a pair
  void TellDVOffset();
  uint64_t m_dvOffsetsTold = 0; //!< CDVLayerMerge::Counts::offsets when it was told last
  unsigned int m_dvOffsetLines = 0; //!< lines of the log about it for this pair
  //! what the packets of an unverified pair said: the base stream becomes Dolby Vision, or the
  //! two tracks go on as two streams
  void CheckDVLayers();
  //! A HEVC stream that no Dolby Vision record declares and whose first packets have an RPU
  //! (CDVLayerMerge::RecordFromRpu()): the packets that were looked at, by stream index, and the
  //! records of the streams that became Dolby Vision so.
  std::map<int, unsigned int> m_dvProbed;
  //! Hades: the packets of a Dolby Vision stream looked at for HDR10+ metadata of its own
  //! (ProbeDualHdr10Plus())
  std::map<int, unsigned int> m_dvDualProbed;
  std::map<int, AVDOVIDecoderConfigurationRecord> m_dvPromoted;
  void ProbeDolbyVision(CDemuxStream* stream, int streamIdx, const uint8_t* data, int size);
  //! Hades: ... or whose packets bring HDR10+ metadata and no RPU, where the HDR10+ metadata are to be
  //! sent as Dolby Vision (CDVHdr10Plus, DVBRIDGE::Hdr10PlusAsDolbyVision()): the streams made so
  std::map<int, bool> m_dvFromHdr10Plus;
  //! Hades: ... or measured from the picture (HDR10 measured as Dolby Vision): the streams made so,
  //! which the probe goes on looking at (their HDR10+ metadata or Dolby Vision give them back)
  std::map<int, bool> m_dvMeasured;
  //! Hades: ... of which the streams that are HLG, sent as Dolby Vision with their picture
  //! converted
  //! to PQ (ProbeHlg(), videoscreen.hadeshlgasdv): given back as HLG, not as HDR10
  std::map<int, bool> m_dvMeasuredHlg;
  //! Hades: the HLG streams that kodi.log was told stay HLG (CDVHdr10Plus::HlgIneligibility())
  std::map<int, bool> m_hlgIneligibleTold;
  void ProbeHlg(CDemuxStream* stream, int streamIdx, bool measurable, bool dolbyVision);
  //! Hades: the access units of a stream looked at whose HDR10+ metadata give no level 1 block, of
  //! one that is otherwise HDR10+ to be sent as Dolby Vision (CDVHdr10Plus::WithoutStatistics())
  std::map<int, unsigned int> m_dvWithoutStatistics;
  void UnmakeMeasured(CDemuxStream* stream, int streamIdx, const char* why);
  //! Hades: ... and a stream whose HDR10+ metadata were sent as Dolby Vision, given back as it was
  //! when the user chose that it is not (DVOutputChoiceChanged()); the HDR type it had before
  void UnmakeFromHdr10Plus(CDemuxStream* stream, int streamIdx, const char* why);
  std::map<int, StreamHdrType> m_dvHdrBefore;
  //! Hades: a Dolby Vision stream with HDR10+ metadata of its own, and which of them it is sent with
  void ProbeDualHdr10Plus(CDemuxStream* stream, int streamIdx, const uint8_t* data, int size);
  //! Hades: a file that carries the picture twice, as Dolby Vision and as HDR10+, in two video
  //! streams: the one that plays (GetPreferredVideoStream(), DVBRIDGE::TwoStreamsOf())
  void ChooseHdrStream();
  //! ... whether the first packets of the HDR10 stream carry HDR10+ metadata, read ahead into
  //! m_prefetched; what was looked at, for the log
  std::string FindHdr10Plus(int index, bool& seen);
  int m_preferredVideo{-1};
  void UpdateDualHdr10Plus(CDemuxStream* stream, int streamIdx);
  void ProbeHdr10Plus(CDemuxStream* stream,
                      int streamIdx,
                      const uint8_t* data,
                      int size,
                      unsigned int& probed,
                      unsigned int done);
  //! the stream is Dolby Vision from here on: VideoPlayer opens its codec again
  void PromoteDolbyVision(CDemuxStream* stream, const AVDOVIDecoderConfigurationRecord& record,
                          const AVCodecParameters* enhancement);
  //! A track of a Dolby Vision group that libavformat knows as HEVC only now (its packets told
  //! it): the pair is looked for again, and the base stream becomes Dolby Vision if it is one.
  void FindLateDVLayers(int streamIdx);
  //! Two HEVC tracks, or a Dolby Vision group, that are not joined: why, and what each track is
  //! (codec, size, framing, Dolby Vision record, PID or track number), once for each line.
  void LogDVNotJoined(const char* reason);
  std::string m_dvNotJoined;
#endif

  struct AVCodecParametersDeleter
  {
    void operator()(AVCodecParameters* codecpar) const { avcodec_parameters_free(&codecpar); }
  };

  struct ProbedStream
  {
    std::unique_ptr<AVCodecParameters, AVCodecParametersDeleter> codecpar;
    AVRational rFrameRate{0, 0};
    AVRational avgFrameRate{0, 0};
    AVRational sampleAspectRatio{0, 0};
  };
  // What avformat_find_stream_info() established, kept across the transport stream re-open.
  std::map<int, ProbedStream> m_probedStreams;

  bool m_streaminfo;
  bool m_reopen = false;
  bool m_checkTransportStream;
  int m_displayTime = 0;
  double m_dtsAtDisplayTime;
  bool m_seekToKeyFrame = false;
  int64_t m_lastPacketPos = -1; //!< Hades: see LastPacketPosition()
  //! Hades: the jumps of the times found when the file was opened (times of the file, DVD time), and the
  //! length of its parts (ms; -1: not found, the length of libavformat stands)
  void ScanTimeline();
  void ApplyTimelineScan(const TimelineScanOutcome& outcome,
                         std::chrono::steady_clock::time_point started,
                         bool background);
  void StopTimelineScan();
  //! Hades: the time the scan of an internet source has, in its thread (its reads are new requests to the server,
  //! each one a round trip or two)
  static constexpr std::chrono::milliseconds TIMELINE_SCAN_TIME_INTERNET{8000};
  std::thread m_timelineThread;
  std::atomic<bool> m_timelineAbort{false};
  std::atomic<bool> m_timelinePending{false};
  std::chrono::steady_clock::time_point m_timelineDeadline; //!< the end of the time of that scan
  //! m_timelineJumps, m_timelineLength and m_timelineSpan, written by the thread of the scan
  mutable CCriticalSection m_timelineSection;
  std::vector<KODI::VIDEOPLAYER::TIMELINE_MAP::Jump> m_timelineJumps;
  int m_timelineLength = -1;
  //! Hades: the time between the first and the last timestamps of the file (DVD time), where its length is that
  //! (MPEG-TS and MPEG-PS read by ScanTimeline())
  std::optional<double> m_timelineSpan;
  double m_startTime = 0;
#ifdef HAVE_LIBBLURAY
  // Hades: the timeline of a Blu-ray playlist played directly (ConvertBlurayTimestamps())
  bool m_blurayTitleTimeWanted{true};
  CDVDInputStreamBluray* m_blurayTitleInput{nullptr}; //!< m_pInput, while it is on that timeline
  uint64_t m_blurayReadBase{0}; //!< where the input had read to when this demuxer opened
  std::map<int, uint64_t> m_blurayReadPos; //!< the position of each stream's last packet
  bool m_blurayTitleTimeMissed{false};
  //! with the disc's menus: only the play items kept at a seamless join are on the timeline
  bool m_blurayNavigation{false};
  //! Hades: m_pInput, when libbluray gives the video of a play item from before its IN time
  //! (MarkBlurayPreroll()); with m_blurayReadBase and m_blurayReadPos
  CDVDInputStreamBluray* m_blurayPrerollInput{nullptr};
  //! Hades: m_pInput, a Blu-ray (SetBlurayTitleShift()); with m_blurayReadBase and m_blurayReadPos
  CDVDInputStreamBluray* m_blurayItemInput{nullptr};
  uint64_t m_blurayPrerolled{0}; //!< packets marked to be decoded and not presented
#endif
  std::vector<ChapterFFmpeg> m_chapters;
};
