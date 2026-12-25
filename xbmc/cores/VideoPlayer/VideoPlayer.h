/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "ChapterTarget.h"
#include "DVDClock.h"
#include "DVDMessageQueue.h"
#include "Edl.h"
#include "FileItem.h"
#include "FilmMemoryItem.h"
#include "IVideoPlayer.h"
#include "PtsOffsetHistory.h"
#include "SeekLeftOut.h"
#include "SeekPending.h"
#include "SourceRate.h"
#include "SubtitleSeekSearch.h"
#include "TimelineMap.h"
#include "VideoOnlyReopen.h"
#include "VideoPlayerAudioID3.h"
#include "VideoPlayerRadioRDS.h"
#include "VideoPlayerSubtitle.h"
#include "VideoPlayerTeletext.h"
#include "cores/DataCacheCore.h"
#include "cores/IPlayer.h"
#include "cores/MenuType.h"
#include "cores/VideoPlayer/DVDDemuxers/BlurayOffsetMetadata.h"
#include "cores/VideoPlayer/DVDInputStreams/BlurayPip.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "guilib/DispResource.h"
#include "threads/SystemClock.h"
#include "threads/Thread.h"
#include "utils/LanguageTag.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace KODI::SUBTITLES::SPEECH
{
class CSubtitleSpeechSync;
}

struct SPlayerState
{
  SPlayerState() { Clear(); }
  void Clear()
  {
    timestamp = 0;
    time = 0;
    startTime = 0;
    timeMin = 0;
    timeMax = 0;
    time_offset = 0;
    dts = DVD_NOPTS_VALUE;
    player_state  = "";
    isInMenu = false;
    menuType = MenuType::NONE;
    chapter = 0;
    chapters.clear();
    rawChapters.clear();
    m_bookmarks.clear();
    canpause = false;
    canseek = false;
    cantempo = false;
    caching = false;
    cache_bytes = 0;
    cache_level = 0.0;
    cache_offset = 0.0;
    cache_time = 0.0;
    lastSeek = 0;
    streamsReady = false;
  }

  double timestamp;         // last time of update
  double lastSeek;          // time of last seek
  double time_offset;       // difference between time and pts

  double time;              // current playback time
  double timeMax;
  double timeMin;
  time_t startTime;
  double dts;               // last known dts

  std::string player_state; // full player state
  bool isInMenu;
  MenuType menuType;
  bool streamsReady;

  // 1-based current chapter, numbered among the chapters visible to the user (i.e. excluding
  // chapters fully hidden by an EDL cut). <=0 means no chapter / unknown
  int chapter;
  // name and start timestamp of chapters visible to the user (chapters fully contained within
  // an EDL cut are omitted).
  std::vector<std::pair<std::string, std::chrono::milliseconds>> chapters;
  // for each entry in `chapters`, the corresponding 1-based chapter index reported by the
  // demuxer/inputstream, used to translate a visible chapter number back to a seekable one.
  std::vector<int> rawChapters;
  // position of the bookmarks
  std::vector<std::chrono::milliseconds> m_bookmarks;

  bool canpause;            // pvr: can pause the current playing item
  bool canseek;             // pvr: can seek in the current playing item
  bool cantempo;
  bool caching;

  int64_t cache_bytes; // number of bytes current's cached
  double cache_level; // current cache level
  double cache_offset; // percentage of file ahead of current position
  double cache_time; // estimated playback time of current cached bytes
};

class CDiscPip;
class CDVDInputStream;

class CDVDDemux;
class CDemuxStream;
class CDemuxStreamVideo;
class CDemuxStreamAudio;
class CStreamInfo;
class CDVDDemuxCC;
class CVideoPlayer;

#define DVDSTATE_NORMAL           0x00000001 // normal dvd state
#define DVDSTATE_STILL            0x00000002 // currently displaying a still frame
#define DVDSTATE_WAIT             0x00000003 // waiting for demuxer read error
#define DVDSTATE_SEEK             0x00000004 // we are finishing a seek request

class CCurrentStream
{
public:
  int64_t demuxerId; // demuxer's id of current playing stream
  int id;     // id of current playing stream
  int source;
  double dts;    // last dts from demuxer, used to find discontinuities
  double dur;    // last frame expected duration
  int dispTime; // display time from input stream
  CDVDStreamInfo hint;   // stream hints, used to notice stream changes
  void* stream; // pointer or integer, identifying stream playing. if it changes stream changed
  int changes; // remembered counter from stream to track codec changes
  bool inited;
  bool demuxDisabled; // disabled in the demuxer since it was opened
  bool replaying; // Demuxer re-reads what was already delivered, up to dts
  unsigned int packets;
  IDVDStreamPlayer::ESyncState syncState;
  double starttime;
  bool starttimePending;
  double cachetime;
  double cachetotal;
  const StreamType type;
  const int player;
  // stuff to handle starting after seek
  double startpts;
  double lastdts;

  enum
  {
    AV_SYNC_NONE,
    AV_SYNC_CHECK,
    AV_SYNC_CONT,
    AV_SYNC_FORCE
  } avsync;

  CCurrentStream(StreamType t, int i)
    : type(t)
    , player(i)
  {
    Clear();
  }

  void Clear()
  {
    id = -1;
    demuxerId = -1;
    source = STREAM_SOURCE_NONE;
    dts = DVD_NOPTS_VALUE;
    dur = DVD_NOPTS_VALUE;
    hint.Clear();
    stream = NULL;
    changes = 0;
    inited = false;
    demuxDisabled = false;
    replaying = false;
    packets = 0;
    syncState = IDVDStreamPlayer::SYNC_STARTING;
    starttime = DVD_NOPTS_VALUE;
    starttimePending = false;
    startpts = DVD_NOPTS_VALUE;
    lastdts = DVD_NOPTS_VALUE;
    avsync = AV_SYNC_FORCE;
  }

  double dts_end()
  {
    if(dts == DVD_NOPTS_VALUE)
      return DVD_NOPTS_VALUE;
    if(dur == DVD_NOPTS_VALUE)
      return dts;
    return dts + dur;
  }
};

//------------------------------------------------------------------------------
// selection streams
//------------------------------------------------------------------------------
struct SelectionStream
{
  StreamType type = StreamType::NONE;
  int type_index = 0;
  std::string filename;
  std::string filename2;  // for vobsub subtitles, 2 files are necessary (idx/sub)
  KODI::UTILS::CLanguageTag language;
  std::string name;
  StreamFlags flags = StreamFlags::FLAG_NONE;
  int source = 0;
  int id = 0;
  int64_t demuxerId = -1;
  std::string codec;
  std::string codecDesc;
  AVCodecID codecId = AV_CODEC_ID_NONE;
  bool hasForcedPgs{false}; // Observed on this stream, independent of FLAG_FORCED.
  int profile = AV_PROFILE_UNKNOWN;
  int channels = 0;
  int bitrate = 0;
  int width = 0;
  int height = 0;
  CRect SrcRect;
  CRect DestRect;
  CRect VideoRect;
  std::string stereo_mode;
  float aspect_ratio = 0.0f;
  StreamHdrType hdrType = StreamHdrType::HDR_TYPE_NONE;
  AVDOVIDecoderConfigurationRecord dovi{};
  uint32_t fpsScale{0};
  uint32_t fpsRate{0};

  bool IsCurrent(const CCurrentStream& current) const
  {
    return demuxerId == current.demuxerId && id == current.id && source == current.source;
  }
};

class CSelectionStreams
{
public:
  CSelectionStreams() = default;

  int TypeIndexOf(StreamType type, int source, int64_t demuxerId, int id) const;
  int CountTypeOfSource(StreamType type, StreamSource source) const;
  /*!
   * \brief Whether the streams of \p type from \p source are \p streams, compared by id
   */
  bool Matches(StreamType type,
               StreamSource source,
               const std::vector<CDemuxStream*>& streams) const;
  int CountType(StreamType type) const;
  SelectionStream& Get(StreamType type, int index);
  const SelectionStream& Get(StreamType type, int index) const;
  bool Get(StreamType type, StreamFlags flag, SelectionStream& out);
  bool Contains(StreamType type, int source, int64_t demuxerId, int id) const;
  void Clear(StreamType type, StreamSource source);
  uint64_t Playback() const { return m_playback; }
  uint64_t SubtitleRevision() const { return m_subtitleRevision; }
  int SubtitlePosition(const CSelectionStreams& previous, int index) const;
  int Source(StreamSource source, const std::string& filename);
  bool MarkForcedPgs(const CCurrentStream& current);
  void Update(SelectionStream& s);
  void Update(const std::shared_ptr<CDVDInputStream>& input, CDVDDemux* demuxer);
  void Update(const std::shared_ptr<CDVDInputStream>& input,
              CDVDDemux* demuxer,
              const std::string& filename2);

  std::vector<SelectionStream> Get(StreamType type);
  template<typename Compare> std::vector<SelectionStream> Get(StreamType type, Compare compare)
  {
    std::vector<SelectionStream> streams = Get(type);
    std::stable_sort(streams.begin(), streams.end(), std::move(compare));
    return streams;
  }

  std::vector<SelectionStream> m_Streams;

protected:
  SelectionStream m_invalid;

private:
  uint64_t m_playback{0};
  uint64_t m_subtitleRevision{0};
};

//------------------------------------------------------------------------------
// main class
//------------------------------------------------------------------------------

struct CacheInfo
{
  double level; // current cache level
  double offset; // percentage of file ahead of current position
  double time; // estimated playback time of current cached bytes
  bool valid;
};

class CProcessInfo;
class CJobQueue;

class CVideoPlayer : public IPlayer, public CThread, public IVideoPlayer,
                     public IDispResource, public IRenderLoop, public IRenderMsg
{
  enum class UpdateStreamDetails : bool
  {
    UPDATE_IF_FLAGGED,
    ALWAYS_UPDATE
  };

public:
  explicit CVideoPlayer(IPlayerCallback& callback);
  ~CVideoPlayer() override;
  bool OpenFile(const CFileItem& file, const CPlayerOptions &options) override;
  bool CloseFile(bool reopen = false) override;
  bool IsPlaying() const override;
  void Pause() override;
  bool HasVideo() const override;
  bool HasAudio() const override;
  bool HasRDS() const override;
  bool HasID3() const override;
  bool IsPassthrough() const override;
  bool CanSeek() const override;
  void Seek(bool bPlus, bool bLargeStep, bool bChapterOverride) override;
  bool SeekScene(Direction seekDirection) override;
  void SeekChapterOrSceneOrBigStep(Direction direction) override;
  void SeekPercentage(float iPercent) override;
  float GetCachePercentage() const override;

  void SetDynamicRangeCompression(long drc) override;
  bool CanPause() const override;
  void SetAVDelay(float fValue = 0.0f) override;
  float GetAVDelay() override;
  bool IsInMenu() const override;

  /*!
   * \brief Get the supported menu type
   * \return The supported menu type
  */
  MenuType GetSupportedMenuType() const override;

  void SetSubTitleDelay(float fValue = 0.0f) override;
  float GetSubTitleDelay() override;
  int GetSubtitleCount() const override;
  int GetSubtitle() override;
  void GetSubtitleStreamInfo(int index, SubtitleStreamInfo& info) const override;
  void SetSubtitle(int iStream) override;
  bool GetSubtitleVisible() const override;
  void SetSubtitleVisible(bool bVisible) override;

  /*!
   * \brief Set the subtitle vertical position,
   * it depends on current screen resolution
   * \param value The subtitle position in pixels
   * \param save If true, the value will be saved to resolution info
   */
  void SetSubtitleVerticalPosition(const int value, bool save) override;

  void AddSubtitle(const std::string& strSubPath) override;

  int GetAudioStreamCount() const override;
  int GetAudioStream() override;
  void SetAudioStream(int iStream) override;

  int GetVideoStream() const override;
  int GetVideoStreamCount() const override;
  void GetVideoStreamInfo(int streamId, VideoStreamInfo& info) const override;
  void SetVideoStream(int iStream) override;

  int GetPrograms(std::vector<ProgramInfo>& programs) override;
  void SetProgram(int progId) override;
  int GetProgramsCount() const override;

  std::shared_ptr<TextCacheStruct_t> GetTeletextCache() override;
  bool HasTeletextCache() const override;
  void LoadPage(int p, int sp, unsigned char* buffer) override;

  int GetChapterCount() const override;
  int GetChapter() const override;
  void GetChapterName(std::string& strChapterName, int chapterIdx = -1) const override;
  int64_t GetChapterPos(int chapterIdx = -1) const override; // chapter start ts in seconds
  int  SeekChapter(int iChapter) override;
  std::vector<std::chrono::milliseconds> GetBookmarks() const override;
  bool HasBookmarks() const;
  void SetBookmarks(const std::vector<std::chrono::milliseconds>& bookmarks) override;

  void SeekTime(int64_t iTime) override;
  bool SeekTimeRelative(int64_t iTime) override;
  void SetSpeed(float speed) override;
  void SetTempo(float tempo) override;
  bool SupportsTempo() const override;
  void FrameAdvance(int frames) override;
  bool OnAction(const CAction &action) override;

  void GetAudioStreamInfo(int index, AudioStreamInfo& info) const override;

  std::string GetPlayerState() override;
  bool SetPlayerState(const std::string& state) override;

  void FrameMove() override;
  void Render(bool clear, uint32_t alpha = 255, bool gui = true) override;
  bool CompositeVideoCapture(KODI::RENDERING::CAPTURE::CaptureResult& result) override;
  void FlushRenderer() override;
  void SetRenderViewMode(int mode, float zoom, float par, float shift, bool stretch) override;
  float GetRenderAspectRatio() const override;
  void GetRects(CRect& source, CRect& dest, CRect& view) const override;
  unsigned int GetOrientation() const override;
  void TriggerUpdateResolution() override;
  bool LeaveDisplay() override; // (Hades)
  bool HasLeftDisplay() override; // (Hades)
  void TakeDisplay() override; // (Hades)
  bool IsRenderingVideo() const override;
  bool HasVisibleOverlay() const override;
  bool IsLiveStream() const override;
  bool IsStreaming() const override;
  bool Supports(EINTERLACEMETHOD method) const override;
  EINTERLACEMETHOD GetDeinterlacingMethodDefault() const override;
  bool Supports(ESCALINGMETHOD method) const override;
  bool Supports(ERENDERFEATURE feature) const override;

  // IDispResource interface
  void OnLostDisplay() override;
  void OnResetDisplay() override;

  bool IsCaching() const override;
  int GetCacheLevel() const override;

  int OnDiscNavResult(void* pData, int iMessage) override;
  void GetVideoResolution(unsigned int &width, unsigned int &height) override;

  CVideoSettings GetVideoSettings() const override;
  void SetVideoSettings(CVideoSettings& settings) override;

  void SetUpdateStreamDetails();
  //! Hades: the speech sync of subtitles from a file (SubtitleSpeech/SubtitleSpeechSync.h)
  KODI::SUBTITLES::SPEECH::CSubtitleSpeechSync* GetSubtitleSpeechSync() const
  {
    return m_speechSync.get();
  }

  //! \brief Note which offset sequence the subtitle stream just opened follows, if any.
  //! Hades: from the player's time `from` on (a play item joined), else for every picture from now
  void UpdateSubtitleOffsetSequence(const CDemuxStream* stream, double from = DVD_NOPTS_VALUE);
  //! Hades: the sequence named by the play item of a Blu-ray that a video packet is read from
  void FollowSubtitleOffsetPlayItem(const DemuxPacket& packet);

protected:
  bool IsBlurayInput() const;
  friend class CSelectionStreams;

  void OnStartup() override;
  void OnExit() override;
  void Process() override;
  void VideoParamsChange() override;
  void GetDebugInfo(std::string &audio, std::string &video, std::string &general) override;
  void UpdateClockSync(bool enabled) override;
  void UpdateRenderInfo(CRenderInfo &info) override;
  void UpdateRenderBuffers(int queued, int discard, int free) override;
  void UpdateGuiRender(bool gui) override;
  void UpdateVideoRender(bool video) override;
  std::optional<int> GetSubtitlePlaneOffset(double pts) override;
  bool SubtitleDepthFromDisc() override;

  virtual void CreatePlayers();
  void DestroyPlayers();

  void Prepare();
  bool ShouldDeferSync(bool ready, std::chrono::steady_clock::time_point now);
  //! Hades: a clock that stands is about to run at this speed: in step with the refreshes of the
  //! output again (CRenderManager::AlignClock())
  void AlignResume(int speed);
  bool m_clockAligned{false}; //!< Hades: the clock was put in step a moment ago, and told to the players
  bool ShouldWaitForSync(std::chrono::steady_clock::time_point now);
  bool OpenStream(CCurrentStream& current, int64_t demuxerId, int iStream, int source, bool reset = true);
  bool OpenAudioStream(CDVDStreamInfo& hint, bool reset = true);
  bool OpenVideoStream(CDVDStreamInfo& hint, bool reset = true);
  bool OpenSubtitleStream(const CDVDStreamInfo& hint);
  bool OpenTeletextStream(CDVDStreamInfo& hint);
  bool OpenRadioRDSStream(CDVDStreamInfo& hint);
  bool OpenAudioID3Stream(CDVDStreamInfo& hint);

  /** \brief Switches forced subtitles to forced subtitles matching the language of the current audio track.
  *          If these are not available, subtitles are disabled.
  */
  void AdaptForcedSubtitles();
  // Hades: nextFollows, the playback goes on with another stream of the type
  // (IDVDStreamPlayerAudio::CloseStreamForNext())
  bool CloseStream(CCurrentStream& current, bool bWaitForBuffers, bool nextFollows = false);

  bool CheckIsCurrent(const CCurrentStream& current, CDemuxStream* stream, DemuxPacket* pkg);
  bool IsReplayedPacket(CDemuxStream* stream, DemuxPacket* packet);
  void ProcessPacket(CDemuxStream* pStream, DemuxPacket* pPacket);
  void ProcessAudioData(CDemuxStream* pStream, DemuxPacket* pPacket);
  void ProcessVideoData(CDemuxStream* pStream, DemuxPacket* pPacket);
  void ProcessSubData(CDemuxStream* pStream, DemuxPacket* pPacket);
  void ProcessTeletextData(CDemuxStream* pStream, DemuxPacket* pPacket);
  void ProcessRadioRDSData(CDemuxStream* pStream, DemuxPacket* pPacket);
  void ProcessAudioID3Data(CDemuxStream* pStream, DemuxPacket* pPacket);

  int  AddSubtitleFile(const std::string& filename, const std::string& subfilename = "");

  /*!
   * \brief Propagate enable stream callbacks to demuxers.
   * \param current The current stream
   * \param isEnabled Set to true to enable the stream, otherwise false
   */
  void SetEnableStream(CCurrentStream& current, bool isEnabled);

  void SetSubtitleVisibleInternal(bool bVisible);
  void ReopenSubtitleStream(const SelectionStream& stream);
  bool RereadSubtitleData();
  /*!
   * \brief Hades: whether the subtitle packets of every stream are kept as they are read
   *        (CSubtitleTrackMemory): a file, not realtime, on the timeline of its demuxer
   */
  bool SubtitleTracksKept() const;
  //! Hades: a packet the demuxer read, kept if it is one of a subtitle stream (m_subtitleTracks)
  void KeepSubtitlePacket(const CDemuxStream* stream, const DemuxPacket* packet);
  /*!
   * \brief Hades: the subtitle stream just opened gets what it needs now from what was read
   * \return false if the memory does not hold it (the stream is read again from the file)
   */
  bool GiveBackSubtitles();
  /*!
   * \brief Hades: with the subtitles hidden, the picture subtitle stream in the language of the
   *        audio is read in place of the one chosen, for the forced objects of its pictures
   *        (ForcedSubtitleStandIn.h). Not on a DVD, nor with the menus of a Blu-ray, whose program
   *        chooses its streams.
   * \param chosen the subtitle stream chosen (by the settings or the user)
   * \return true where a stream is read for them: the one chosen, or one in its place; false where
   *         none can be (Kodi's own rule then applies)
   */
  bool ReadForcedInAudioLanguage(const SelectionStream& chosen);
  //! Hades: the stream chosen comes back in place of the one that stood in for it, to be shown
  void EndForcedStandIn();
  //! Hades: the stream that stands in is forgotten: the one read becomes the one chosen
  void ForgetForcedStandIn();
  //! Hades: the hidden stream \p chosen is about to be closed, with none read in its place, and
  //! stays the one chosen. A DVD's navigator keeps the choice of its own streams.
  void KeepHiddenChoice(const SelectionStream& chosen);

  enum SubtitleChange
  {
    FLAG_STATUS_CHANGE = 0x0001,
    FLAG_STREAMINFO_CHANGE = 0x0002,
  };
  void NotifySubtitleUpdate(int flags);
  void NotifyAudioUpdate();
  void NotifyVideoUpdate();

  /**
   * one of the DVD_PLAYSPEED defines
   */
  void SetPlaySpeed(int iSpeed);

  enum ECacheState
  {
    CACHESTATE_DONE = 0,
    CACHESTATE_FULL,     // player is filling up the demux queue
    CACHESTATE_INIT,     // player is waiting for first packet of each stream
    CACHESTATE_PLAY,     // player is waiting for players to not be stalled
    CACHESTATE_FLUSH,    // temporary state player will choose startup between init or full
  };

  void SetCaching(ECacheState state);

  double GetQueueTime();
  CacheInfo GetCachingTimes();

  void FlushBuffers(double pts, bool accurate, bool sync);
  /*!
   * \brief Hades: after a seek to target (the time the subtitles are looked up at), a search for
   *        the text lines on screen there that are stored before where the demuxer reads again
   */
  void StartSubtitleSearch(double target);
  //! Hades: the lines that search found, given to the subtitle player while still on screen
  void DeliverFoundSubtitles();

  void HandleMessages();
  void HandlePlaySpeed();
  /*!
   * \brief Hades: called by the input on this thread while a read of a packet waits for a source
   *        that stopped sending (IOControl::READ_WAIT), with how long it has waited: when the
   *        players have run dry, the player buffers (the clock stops) as HandlePlaySpeed() would,
   *        and says so on screen
   */
  void OnInputWait(std::chrono::milliseconds waited);
  //! Hades: after the read of a packet: the end of such a wait, in the log
  void InputWaitEnded();
  //! Hades: a request for another file (PLAYER_OPENFILE) waits in the queue
  bool OpenFilePending();
  /*!
   * \brief Hades: from OpenFile(), after it queued the request: when the thread is held by the file
   *        it has (opening it, or a read of a packet that has lasted HELD_READ), that file's reads
   *        and its open end, so the request is taken now (issue #21)
   */
  void SupersedeHeldFile();
  //! Hades: the input SupersedeHeldFile() may abort (this thread sets it; nullptr before it goes)
  void SetInputForAbort(CDVDInputStream* input);
  //! Hades: Prepare() could not open the file: an error, unless another file is asked for
  void PrepareFailed();
  //! Hades: the loop of Process(): plays the file, and those asked for meanwhile
  void PlayLoop();
  /*!
   * \brief Hades: as the loop ends: false where another file was asked for meanwhile (the loop
   *        runs again and opens it); otherwise the thread takes no more requests from now on, and
   *        OpenFile() waits for it to end and starts another one (m_openSection)
   */
  bool TakeOpensNoMore();
  bool IsInMenuInternal() const;
  void SynchronizeDemuxer();
  bool IsNearStreamEnd(std::chrono::milliseconds time) const;
  //! Hades: puts a seek to targetMs (as GetTime() reports it) to the player. Asked for from the
  //! thread that draws the interface and the video, it is not waited for (CSeekPending); from any
  //! other thread, as before, for up to 500 ms (SynchronizeDemuxer()).
  void PutSeek(const CDVDMsgPlayerSeek::CMode& mode, double targetMs, int64_t offsetMs);
  std::shared_ptr<CSeekPending> m_seekPending = std::make_shared<CSeekPending>();
  //! Hades: the last inaccurate seek left out while the video of the seek before it was not in
  //! sync, to targetMs (as GetTime() reports it): kept, to be made once it is (CSeekLeftOut)
  void KeepSeekLeftOut(CDVDMsgPlayerSeek& msg, double targetMs, double nowMs);
  //! Hades: the step kept is thrown away, for the reason why, if there is one
  void DropSeekLeftOut(const char* why);
  //! Hades: the step kept is made once the video is in sync, or thrown away after waiting too long
  //! or for a seek asked for after it
  void ApplySeekLeftOut();
  CSeekLeftOut m_seekLeftOut;
  /*!
   * \brief Hades: the settings kept for the film or episode that plays (FilmMemory.h), where it
   *        has an identity of its own (m_film): taken again once its streams are known (after the
   *        demuxer opened, before the streams to play are chosen), by the callback of the player
   *        (IPlayerCallback::RestoreFilmSettings()), after the settings kept for its path
   */
  void RestoreFilmSettings();
  //! Hades: ... and kept again when it closes, with what the user chose (on the queue of the
  //! callbacks, after the settings kept for its path)
  void StoreFilmSettings(const CVideoSettings& vs);
  KODI::FILMMEMORY::FilmState m_film;
  void QueueAutoSceneSkip(std::chrono::milliseconds seekTime);
  void MarkCommBreakSkipped(const EDL::Edit& edit, std::chrono::milliseconds seekTime);
  void CheckAutoSceneSkip();
  bool CheckContinuity(CCurrentStream& current, DemuxPacket* pPacket);
  //! Hades: the position in the file of the packet read last, or -1 (TIMELINE_MAP)
  int64_t LastPacketPosition() const;
  double SeekIntoPart(double targetPlayer, double demuxMs, double start, double partOffset);
  bool SeekPartBytes(double targetPlayer, double demuxMs, double* start);
  //! Hades: from fast forward to play, whether to go on from the picture on screen (PlayFromPicture.h)
  bool GoesOnFromPicture();
  bool CheckSceneSkip(const CCurrentStream& current);
  std::chrono::milliseconds GetEdlTime(const CCurrentStream& current) const;
  std::chrono::milliseconds GetSourceStreamLength() const;
  int DemuxStreamLength() const;
  bool CheckPlayerInit(CCurrentStream& current);
  void UpdateCorrection(DemuxPacket* pkt, double correction);
  void UpdateTimestamps(CCurrentStream& current, DemuxPacket* pPacket);
  IDVDStreamPlayer* GetStreamPlayer(unsigned int player);
  void SendPlayerMessage(std::shared_ptr<CDVDMsg> pMsg, unsigned int target);

  bool ReadPacket(DemuxPacket*& packet, CDemuxStream*& stream);
  //! Hades: the packets of the subtitle file while the audio and video queues are full
  //! (queuesFull()), as long as the subtitle player takes them and no message waits
  void ReadSubtitleFileWhileFull(const std::function<bool()>& queuesFull);
  bool IsValidStream(const CCurrentStream& stream);
  bool IsBetterStream(const CCurrentStream& current, CDemuxStream* stream);
  void CheckBetterStream(CCurrentStream& current, CDemuxStream* stream);
  void CheckStreamChanges(CCurrentStream& current, CDemuxStream* stream);
  /*!
   * \brief Hades: on a Blu-ray, the audio or subtitle stream of the demuxer that the player plays from
   *        now on is the one IsBetterStream() keeps (m_dvd), and is told to the disc
   *        (CDVDInputStreamBluray::SelectAudioStream(), SelectSubtitleStream()). Nothing for any
   *        other input.
   * \param visible For a subtitle stream, whether the player shows it
   */
  void TellDiscStreamChoice(StreamType type, int64_t demuxerId, int id, int source, bool visible);
  //! Hades: a Blu-ray playlist played directly: the streams OpenDefaultStreams() opened, as above
  void TellDiscDefaultStreams();
  void ReopenSubtitleFileKept();

  bool OpenInputStream();
  bool OpenDemuxStream();
  /*!
   * \brief Hades: a Blu-ray's BD-J title waits for playback: nothing to demux yet.
   * \return 0 no, 1 a screen with no playlist, 2 a playlist selected, not started
   */
  int DiscWaitState(bool drain);
  //! Hades (point 32): a Blu-ray's BD-J title held at a still (BlurayStillWait.h)
  bool DiscStillWait();
  //! Hades: the timed still of a disc ends at its deadline (a still of 0 never does): true where it
  //! ended now
  bool SkipStillAtDeadline();
  //! Hades (point 32): the demuxer waits for the disc to play again after a still
  //! (OpenDemuxStream())
  bool m_bdjStillWait{false};
  /*!
   * \brief Hades: present a BD-J screen with no playlist (busy dialog gone, fullscreen video
   *        window, keys to the disc) once it has stayed so with menu graphics up for a while,
   *        so that a normal start drawing a logo first is not announced early.
   */
  void CheckMenuOnlyStart(bool noPlaylist);
  //! Hades: playback has started (fullscreen video window, OnAVStarted)
  void SignalStreamsReady();
  /*!
   * \brief Hades: BD-J presentation timing, the player's side: release what libbluray held
   *        for the application up to where the picture is.
   * \param waitingInRead the input stream waits inside a read for it: paused or filling the
   *        buffers, the picture does not move, so everything is released (as without it)
   */
  void ReleaseBdjPresented(bool waitingInRead);
  //! Hades: a flush, a seek or a new stream: everything held goes to the application now
  void ReleaseAllBdjPresented();
  void CloseDemuxer();
  void OpenDefaultStreams(bool reset = true);
  void UpdateHasVideoAudio();
  //! \brief Opens the audio stream again when the audio engine has a sink again (see
  //! m_audioOutputFailed).
  void RetryAudioOutput();

  void UpdatePlayState(double timeout);
  double GetCaughtUpClock();
  void GetGeneralInfo(std::string& strVideoInfo);
  int64_t GetUpdatedTime();
  int64_t GetTime() const;
  float GetPercentage();

  virtual bool CanTempo();

  virtual void UpdateContent();
  void UpdateContentState();

  void UpdateFileItemStreamDetails(CFileItem& item, UpdateStreamDetails update);
  /*!
   * \brief Hades: what this playback found of the HDR of its video, put on \p item for the
   *        details that the library keeps of it (video/PlayedVideoHdr.h)
   */
  void AttachPlayedVideo(CFileItem& item) const;
  /*!
   * \brief Turns the closing \p item into what is saved for it, for a disc played through its menu
   * the main title played.
   * \return false for a Blu-ray closed in its menu before a title played, as no settings belong to
   * what it would have played (Hades: and for a file that never opened)
   */
  bool UpdateClosingItem(CFileItem& item, bool& closed);
  void SaveInputStreamState();
  int GetPreviousChapter();
  //! Hades: the chapter before, from the one asked for while a step to it is under way
  //! (m_chapterTarget), else GetPreviousChapter()
  int PreviousChapterOfStep();
  //! Hades: the chapter that the last step to a chapter asked for, until the player is there
  CChapterTarget m_chapterTarget;
  std::optional<std::chrono::milliseconds> GetChapterPosMs(int chapterIdx = -1) const;
  // Translate a 1-based visible chapter number (as seen by GetChapter()/GetChapterCount())
  // to the 1-based chapter index expected by the demuxer/inputstream. Falls back to
  // returning visibleChapter unchanged if no mapping is available yet.
  int ToRawChapter(int visibleChapter) const;
  int GetPreviousBookmark(std::chrono::milliseconds ts);
  int GetNextBookmark(std::chrono::milliseconds ts);
  std::optional<std::chrono::milliseconds> GetBookmarkPos(int idx);

  struct SeekCandidate
  {
    int64_t targetTime;
    std::function<void()> action;
  };

  enum class SeekStep
  {
    NORMAL,
    LARGE,
  };

  static int64_t CalcTimeOrPercentSeekTarget(int64_t time,
                                             int64_t maxTime,
                                             Direction direction,
                                             SeekStep step);
  std::optional<SeekCandidate> GetTimeOrPercentSeekCandidate(int64_t time,
                                                             Direction direction,
                                                             SeekStep step);
  std::optional<SeekCandidate> GetChapterSeekCandidate(int64_t time, Direction direction);
  std::optional<SeekCandidate> GetBookmarkSeekCandidate(int64_t time, Direction direction);
  std::optional<SeekCandidate> GetSceneSeekCandidate(int64_t time, Direction direction);
  void SeekToNearestTarget(Direction direction,
                           SeekStep step,
                           bool includeChapters,
                           bool includeScenes);
  void ExecuteTimeSeek(int64_t target, Direction direction, bool accurate);
  bool EvaluateIsStreaming() const;

  struct SpeedChangeNotifications
  {
    bool resumed{false};
    bool speedChanged{false};
  };
  // Callbacks to raise for a PLAYER_SETSPEED transition. Unpausing to normal or tempo
  // speed is excluded because SetSpeed() already raises OnPlayBackResumed.
  static SpeedChangeNotifications GetSpeedChangeNotifications(int previousSpeed,
                                                              int newSpeed,
                                                              bool isTempo);

  bool m_players_created;

  CFileItem m_item;
  //! Hades: the item is one of the test patterns (/usr/share/hades/patterns): its pictures stay an hour each, and
  //! a chapter back is the pattern before (CheckContinuity(), GetPreviousChapter())
  std::atomic<bool> m_hadesPatterns{false};
  //! Hades: the chapter of them that was last seen to play (UpdatePlayState())
  int m_hadesCard{0};
  //! Hades: its pictures stay as long as its times say: the test patterns, the still of a photo of HDR
  std::atomic<bool> m_hadesStills{false};
  //! Hades: the decoder of the test patterns was drained at the end of the input since the last flush
  bool m_hadesStillsDrained{false};
  CPlayerOptions m_playerOptions;
  bool m_bAbortRequest;
  bool m_error;
  bool m_bCloseRequest;

  ECacheState  m_caching;
  XbmcThreads::EndTime<> m_cachingTimer;

  std::unique_ptr<CProcessInfo> m_processInfo;

  CCurrentStream m_CurrentAudio;
  CCurrentStream m_CurrentVideo;
#ifdef HAVE_DVBRIDGE
  //! A file was prepared: its first video stream evaluates the Dolby Vision intent again
  bool m_dvNewFile = false;
  //! Hades: the output chosen for the video (DVBRIDGE::OutputChoice) when its video stream was
  //! opened: a choice of the user that differs from it opens that stream again (DVChoiceChanged())
  int m_dvChoiceOpened = 0;
  bool DVChoiceChanged() const;
  //! Hades: the video stream that plays opened again alone, the audio left playing, for another
  //! output chosen for the video (VideoOnlyReopen.h): what the other streams' packets read again
  //! up to are, and since when it waits for the video
  struct VideoOnlyState
  {
    bool active = false;
    bool videoBack = false;
    std::chrono::steady_clock::time_point at;
    KODI::VIDEOPLAYER::CRequeueFilter audio;
    KODI::VIDEOPLAYER::CRequeueFilter subtitle;
    KODI::VIDEOPLAYER::CRequeueFilter teletext;
    KODI::VIDEOPLAYER::CRequeueFilter rds;
    KODI::VIDEOPLAYER::CRequeueFilter id3;
  } m_videoOnly;
  bool ReopenVideoOnly(const SelectionStream& st);
  void EndVideoOnly(const char* why);
  //! a packet read again that its player was sent before: thrown away (freed), true
  bool DropRequeued(KODI::VIDEOPLAYER::CRequeueFilter& filter, DemuxPacket* packet);
#endif
  CCurrentStream m_CurrentSubtitle;
  /*!
   * \brief Hades: the subtitle stream chosen while another one, in the language of the audio, is
   *        read in its place with the subtitles hidden (ReadForcedInAudioLanguage()): the one the
   *        player reports as chosen, and the one shown when the subtitles are turned on again.
   *        Also the one chosen where its stream was closed as it was hidden, with none read in its
   *        place (KeepHiddenChoice()). Its source is STREAM_SOURCE_NONE where the stream open is
   *        the one chosen.
   */
  struct
  {
    int source = STREAM_SOURCE_NONE;
    int64_t demuxerId = -1;
    int id = -1;
  } m_subtitleStandInFor;
  CCurrentStream m_CurrentTeletext;
  CCurrentStream m_CurrentRadioRDS;
  CCurrentStream m_CurrentAudioID3;

  CSelectionStreams m_SelectionStreams;
  std::vector<ProgramInfo> m_programs;

  struct SContent
  {
    mutable CCriticalSection m_section;
    CSelectionStreams m_selectionStreams;
    std::vector<ProgramInfo> m_programs;
    int m_videoIndex{-1};
    int m_audioIndex{-1};
    int m_subtitleIndex{-1};
  } m_content;

  int m_playSpeed;
  int m_streamPlayerSpeed;
  int m_demuxerSpeed = DVD_PLAYSPEED_NORMAL;
  struct SSpeedState
  {
    double lastpts{0.0}; // holds last display pts during ff/rw operations
    int64_t lasttime{0};
    double lastseekpts{0.0};
    double lastabstime{0.0};

    void Reset(double pts)
    {
      *this = {};
      if (pts != DVD_NOPTS_VALUE)
      {
        lastseekpts = pts;
      }
    }
  } m_SpeedState;

  /*! What CheckContinuity() has taken off the demuxer's timestamps to keep the player
      clock monotonic. Read by the render thread (see GetSubtitlePlaneOffset), so atomic. */
  std::atomic<double> m_offset_pts{0.0};
  //! Hades: the parts of the file between its jumps, and their offsets (KODI::VIDEOPLAYER::TIMELINE_MAP)
  KODI::VIDEOPLAYER::TIMELINE_MAP::CTimelineMap m_timeline;
  //! Hades: the parts found by the demuxer are in m_timeline, or none will be (SeedTimeline())
  bool m_timelineSeeded{false};
  //! Hades: the jumps that playback put in m_timeline are not in the demuxer's length (DemuxStreamLength())
  bool m_timelineFoundApart{true};
  void SeedTimeline(bool seeking = false);

  CDVDMessageQueue m_messenger;
  std::unique_ptr<CJobQueue> m_outboundEvents;

  std::unique_ptr<IDVDStreamPlayerVideo> m_VideoPlayerVideo;
  std::unique_ptr<IDVDStreamPlayerAudio> m_VideoPlayerAudio;
  std::unique_ptr<CVideoPlayerSubtitle> m_VideoPlayerSubtitle;
  // Hades: the subtitle lines on screen after a seek, stored before where the demuxer reads again
  std::unique_ptr<CSubtitleSeekSearch> m_subtitleSearch = std::make_unique<CSubtitleSeekSearch>();
  // Hades: subtitles from a file matched to the speech of the sound (made in the constructor)
  std::unique_ptr<KODI::SUBTITLES::SPEECH::CSubtitleSpeechSync> m_speechSync;
  // Hades: the subtitle packets of every stream as read, for a switch of stream (on the player's
  // thread only)
  CSubtitleTrackMemory m_subtitleTracks;
  uint32_t m_cacheReadRate{0}; //!< bytes/s the cache read while playing (last known)
  std::unique_ptr<CDVDTeletextData> m_VideoPlayerTeletext;
  std::unique_ptr<CDVDRadioRDSData> m_VideoPlayerRadioRDS;
  std::unique_ptr<CVideoPlayerAudioID3> m_VideoPlayerAudioID3;

  CDVDClock m_clock;
  CDVDOverlayContainer m_overlayContainer;

  // Hades: the picture-in-picture commentary of a Blu-ray (CDiscPip), from the first playlist of it
  // that has one. The disc tells it from the thread that reads it or from the one of a menu's
  // button; it is made, fed and ended on the player's.
  std::unique_ptr<CDiscPip> m_discPip;
  CCriticalSection m_discPipSection;
  KODI::BLURAYPIP::State m_discPipState;
  std::atomic<bool> m_discPipTold{false};
  void UpdateDiscPip();
  void EndDiscPip();
  bool GiveDiscPip(const CDemuxStream& stream, DemuxPacket* packet);
  void NextDiscCommentary(); //!< ACTION_DISC_COMMENTARY

  std::shared_ptr<CDVDInputStream> m_pInputStream;
  std::unique_ptr<CDVDDemux> m_pDemuxer;
  std::shared_ptr<CDVDDemux> m_pSubtitleDemuxer;
  std::unordered_map<int64_t, std::shared_ptr<CDVDDemux>> m_subtitleDemuxerMap;
  // Hades: the subtitle file shown over a Blu-ray when the player goes on to the disc's next stream
  // (another playlist, or a join of play items that is not seamless), shown again there
  // (ReopenSubtitleFileKept())
  struct SSubtitleFileKept
  {
    int64_t demuxerId;
    int id;
    int source;
  };
  std::optional<SSubtitleFileKept> m_subtitleFileKept;
  std::unique_ptr<CDVDDemuxCC> m_pCCDemuxer;

  CRenderManager m_renderManager;

  struct SDVDInfo
  {
    void Clear()
    {
      state                =  DVDSTATE_NORMAL;
      iSelectedSPUStream   = -1;
      iSelectedAudioStream = -1;
      iSelectedVideoStream = -1;
      iDVDStillTime = std::chrono::milliseconds::zero();
      iDVDStillStartTime = {};
      syncClock = false;
    }

    int state;                // current dvdstate
    bool syncClock;
    std::chrono::milliseconds
        iDVDStillTime; // total time in ticks we should display the still before continuing
    std::chrono::time_point<std::chrono::steady_clock>
        iDVDStillStartTime; // time in ticks when we started the still
    int iSelectedSPUStream;   // mpeg stream id, or -1 if disabled
    int iSelectedAudioStream; // mpeg stream id, or -1 if disabled
    int iSelectedVideoStream; // mpeg stream id or angle, -1 if disabled
  } m_dvd;

  SPlayerState m_State;
  double m_stateClock{0.0}; // GetCaughtUpClock() when m_State.time was set
  mutable CCriticalSection m_StateSection;
  XbmcThreads::EndTime<> m_syncTimer;

  std::optional<std::chrono::steady_clock::time_point> m_syncStartPtsWait;

  std::optional<std::chrono::steady_clock::time_point> m_syncWait;
  //! Hades: the stream players that the last flush did not wait for, their stream not open
  //! (SYNCSOURCE_AUDIO, SYNCSOURCE_VIDEO), as the log said it last (FlushBuffers())
  unsigned int m_flushNotOpenTold{0};

  //! Hades: OnInputWait(), given to the input around the reads of packets (ReadPacket())
  const std::function<void(std::chrono::milliseconds)> m_inputWaitFn{
      [this](std::chrono::milliseconds waited) { OnInputWait(waited); }};
  struct InputWaitState
  {
    bool active{false}; // a read waits, or waited, for its source
    bool paused{false}; // and the player stopped its clock for it
    std::chrono::milliseconds waited{0};
    std::optional<std::chrono::milliseconds> toldAt; // the notification, last at this wait
  } m_inputWait;

  //! Hades: a buffering of a cached input, and what its source sent meanwhile (SourceRate.h)
  struct BufferingState
  {
    std::optional<std::chrono::steady_clock::time_point> since; // its first pass
    // what the cache had taken from its source then (or, for a cache that does not count it, where
    // the input was and what the cache held ahead of it), how long it had waited for it, its seeks
    int64_t startBytes{-1};
    int64_t startWaitMs{0};
    uint32_t startSeeks{0};
    uint32_t startFillSeeks{0};
    bool counted{false};
    bool told{false}; // the user was told that the source is slower than the video (once a file)
    int64_t sourceBytes{-1}; // what the cache took from its source, at the last pass (-1: not counted)
    uint32_t needed{0}; // and the bytes a second that it was told that the video takes
    SOURCE_RATE::CRefill refill; // when the video goes on, and what the skin shows until then
  } m_buffering;
  //! Hades: the queues got what the video needs to go on, on each pass of a buffering (SourceRate.h)
  bool FilledToPlay();
  //! Hades: on each pass of a buffering (ends: false), and as it ends (true)
  void WatchBuffering(bool ends);
  //! Hades: what the player information says of the source (CDataCacheCore::SSourceRead), with each
  //! state of the playback; status: that of the cache, nullptr where there is none
  void PublishSourceRead(const XFILE::SCacheStatus* status, double queueMs);
  CDataCacheCore::SSourceRead m_sourceRead;

  //! Hades: SupersedeHeldFile(). A read of a packet takes milliseconds; one that has lasted this
  //! long waits for its drive or its source.
  static constexpr std::chrono::milliseconds HELD_READ{500};
  std::atomic<bool> m_preparing{false}; // Prepare() runs
  std::atomic<int64_t> m_packetReadSince{0}; // steady_clock ticks at the start of a read of a packet
  std::atomic<bool> m_supersede{false}; // another file is asked for while this one held the thread
  CCriticalSection m_inputAbortSection;
  CDVDInputStream* m_inputForAbort{nullptr};
  //! Hades: OpenFile() gives a request to the thread while m_takingOpens (set as it starts the
  //! thread, cleared by TakeOpensNoMore() as the thread ends); both under m_openSection
  CCriticalSection m_openSection;
  bool m_takingOpens{false};
  //! Hades: m_item is written by this thread (and OpenFile() before it starts) under this lock,
  //! which other threads take to read it (PlaylistTypeHint())
  mutable CCriticalSection m_itemSection;
  //! Hades: the property "playlist_type_hint" of m_item, from any thread
  int PlaylistTypeHint() const;

  CEdl m_Edl;
  bool m_SkipCommercials;

  bool m_HasVideo;
  bool m_HasAudio;
  //! The audio engine had no sink for the audio stream (PLAYER_AUDIO_OUTPUT_FAILED): the stream
  //! is closed and the video plays alone. No audio stream is opened by itself until the next
  //! file or until the user chooses one, except the one that was closed when an engine that
  //! had no sink at all has one again (RetryAudioOutput(), a few times for each file).
  bool m_audioOutputFailed{false};
  bool m_audioOutputNotified{false}; //!< the user was told, once for each file or choice
  // the stream that was closed
  int m_audioFailedSource{0};
  int64_t m_audioFailedDemuxerId{-1};
  int m_audioFailedId{-1};
  static constexpr unsigned int MAX_AUDIO_RETRIES = 3;
  unsigned int m_audioRetries{0};
  bool m_audioRetryArmed{false}; //!< the engine's sink is waited for
  XbmcThreads::EndTime<> m_audioRetryTimer;

  bool m_updateStreamDetails{false};

  /*! Hades: the picture goes to another display (LeaveDisplay()): the player thread closes the video
      and the sound and waits (WaitForDisplay()) until the thread that draws, which moves the output
      meanwhile, says that they open again (TakeDisplay()) */
  enum class DisplayLeave
  {
    NO,
    ASKED, //!< the player thread has not got to it
    CLOSES,
    CLOSED,
    LEFT, //!< ... and its renderer went too
    OPENS, //!< they are to open again
  };
  std::atomic<DisplayLeave> m_displayLeave{DisplayLeave::NO};
  void WaitForDisplay();

  std::atomic<bool> m_displayLost;
  //! Hades: held while the state of the display is changed and told to the stream players
  //! (OnLostDisplay(), OnResetDisplay()), and while a stream player that opens is told it
  //! (OpenAudioStream(), OpenVideoStream()): each player gets the pause of the last change last
  CCriticalSection m_displayLostSection;

  /*! Hades: playback started on a BD-J screen with no stream behind it (a screen with no
      playlist); HasVideo() says so, so that the fullscreen video window owns the screen and
      the remote. Read from the GUI thread. */
  std::atomic<bool> m_discMenuOnly{false};
  std::chrono::steady_clock::time_point m_menuOnlyCandidateSince{};

  /*! Hades: BD-J presentation timing - each newly held sequence number of libbluray, stamped
      with the time of the read it was held at (the last packet handed on), released when the
      clock gets there. Player thread. */
  struct SBdjStamp
  {
    double pts;
    uint32_t seq;
  };
  std::deque<SBdjStamp> m_bdjStamps;

  double m_messageQueueTimeSize{0.0};

  /*! Blu-ray 3D: the offset sequence the subtitle stream being shown follows, which is
      what places its plane in depth, or -1 when the title gives it none. */
  std::atomic<int> m_subtitleOffsetSequence{-1};
  //! Hades: the sequence of m_subtitleOffsetSequence once the title was seen to carry it (until the
  //! subtitle stream changes), or -1: SubtitleDepthFromDisc()
  std::atomic<int> m_subtitleOffsetCarried{-1};
  //! Hades: the subtitle stream (uniqueId) whose depth kodi.log last told, or -1
  int m_subtitleOffsetLogStream{-1};
  //! Hades: the play item of the Blu-ray whose playlist named m_subtitleOffsetSequence (player
  //! thread): FollowSubtitleOffsetPlayItem()
  uint32_t m_subtitleOffsetPlayItem{0};

  /*! Blu-ray 3D: the plane offsets of the title being played, filled in by the demuxer as
      the dependent view is read. Asked for by the render thread, so guarded. */
  std::shared_ptr<KODI::VIDEO::BLURAY::COffsetMetadataStore> m_offsetMetadata;
  //! Hades: the cuts of the Matroska edition chosen before playback (MatroskaEditionChoice)
  std::vector<EDL::Edit> m_editionCuts;
  //! Hades: those of them that CEdl::AddEdit() took into the edit list (one that overlaps an edit
  //! of an edit decision list file, or is identical to it, is refused)
  std::vector<EDL::Edit> m_editionCutsInList;
  //! Hades: the edition that plays, as the player state saved with resume points and bookmarks
  //! (MKV_EDITIONS::StateTag()); empty where no edition plays (nothing is saved then, as in Kodi)
  std::string m_editionStateTag;
  //! Hades: the file has editions to choose from, or one plays: positions are placed by edition
  //! (EditionSavedPosition(); a position without a state is the file as it is stored)
  bool m_editionFile = false;
  //! Hades: the edition of the bookmark whose seek comes next (PLAYER_SET_STATE, then the seek)
  std::optional<std::string> m_seekStateTag;
  std::optional<std::chrono::milliseconds> EditionSavedPosition(const std::string& state,
                                                                std::chrono::milliseconds saved);
  mutable CCriticalSection m_offsetMetadataSection;
  //! Hades: the offset each picture shown was read with (under m_offsetMetadataSection):
  //! GetSubtitlePlaneOffset(), KODI::VIDEOPLAYER::PTS_OFFSET
  KODI::VIDEOPLAYER::PTS_OFFSET::CHistory m_offsetRead;
  //! Hades: the offset sequence of the subtitle stream of each picture shown, as its play item
  //! named it (under m_offsetMetadataSection): GetSubtitlePlaneOffset(),
  //! KODI::VIDEOPLAYER::PTS_OFFSET::CSequenceHistory
  KODI::VIDEOPLAYER::PTS_OFFSET::CSequenceHistory m_sequenceRead;
  //! Hades: m_offset_pts set anew: every picture from now on is read with it
  void OffsetReadAnew();
  //! Hades: the time of the title less the player's, of the pictures from each time of the player
  //! on (DemuxPacket::titleShift, of the video packets): the lines of a subtitle file are timed to
  //! the title. On the player's thread.
  KODI::VIDEOPLAYER::PTS_OFFSET::CTitleShift m_titleShift;
  double m_titleShiftTold{0.0}; //!< Hades: the shift the log last told, for this file
  //! Hades: the title's time less the player's when a subtitle file of pictures was read last, of
  //! the picture shown (KODI::VIDEOPLAYER::SUBTITLE_FILE_TIME::Moved())
  std::optional<double> m_subtitleFilePlaced;
  //! Hades: the lines of a subtitle file of pictures follow the title's time of the picture shown;
  //! where it jumps against the player's, the file is read again. On the player's thread.
  void UpdateSubtitleFileTime();
  //! Hades: the time in a subtitle file of a time of the player: on the title's time where a title
  //! tells it (KODI::VIDEOPLAYER::SUBTITLE_FILE_TIME), else the player's time as it was
  double SubtitleFileTimeOf(double pts) const;
  //! Hades: of a packet, the time of its title less the player's; 0 where not known
  static double TitleShiftOf(const DemuxPacket& packet)
  {
    return packet.titleShift != DVD_NOPTS_VALUE ? packet.titleShift + packet.m_ptsOffset : 0.0;
  }
};
