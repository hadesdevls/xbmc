/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "EdlEdit.h"
#include "threads/CriticalSection.h"
#include "utils/SourceOrigin.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class IPlayer;

class CDataCacheCore
{
public:
  CDataCacheCore();
  virtual ~CDataCacheCore();
  static CDataCacheCore& GetInstance();
  void Reset();
  void SetPlayerOwner(const IPlayer* player);
  bool ResetForPlayer(const IPlayer* player);
  void ResetAudioCache();
  bool HasAVInfoChanges();
  void SignalVideoInfoChange();
  void SignalAudioInfoChange();
  void SignalSubtitleInfoChange();

  // player video info
  void SetVideoDecoderName(std::string name, bool isHw);
  std::string GetVideoDecoderName();
  bool IsVideoHwDecoder();
  void SetVideoDeintMethod(std::string method);
  std::string GetVideoDeintMethod();
  void SetVideoPixelFormat(std::string pixFormat);
  std::string GetVideoPixelFormat();
  void SetVideoStereoMode(std::string mode);
  std::string GetVideoStereoMode();
  //! Hades: the size of the picture of one eye of a 3D video, as it was decoded; 0 x 0 for a 2D one
  void SetVideoEyeSize(int width, int height);
  std::pair<int, int> GetVideoEyeSize();
  //! Consume a change once, only if the caller still sees the current input layout.
  bool ConsumeVideoStereoModeChange(const std::string& mode);
  //! Hades: why the second view of a 3D video of two views (KODI::MULTIVIEW) is not shown, for the
  //! player information: "slow" (the processor did not decode both in time, and the video went
  //! back to its base view), "dvipt" (Dolby Vision whose base layer is no picture by itself: one
  //! view is rebuilt), or empty
  void SetVideoSecondView(std::string why);
  //! Hades: what holds back a 3D video whose two views are both decoded: "draw", "copy" or nothing
  void SetVideoViewsHeldBy(std::string stage);
  //! Hades: ... and that one of every so many of its pictures is shown (1: all of them)
  void SetVideoViewsPace(int every);
  //! Hades: with the two above, in one word (PLAYERINFO::ViewsWord())
  std::string GetVideoSecondView();
  void SetVideoDimensions(int width, int height);
  int GetVideoWidth();
  int GetVideoHeight();
  void SetVideoFps(float fps);
  float GetVideoFps();
  //! Hades: the pictures that the video player dropped and that its renderer skipped since the
  //! video began (the "drop" and "skip" of the debug information of the player), for the player
  //! information. Written by the video thread each time its information is updated.
  void SetVideoDropSkip(int dropped, int skipped)
  {
    m_videoDropped.store(dropped, std::memory_order_relaxed);
    m_videoSkipped.store(skipped, std::memory_order_relaxed);
  }
  int GetVideoDropped() const { return m_videoDropped.load(std::memory_order_relaxed); }
  int GetVideoSkipped() const { return m_videoSkipped.load(std::memory_order_relaxed); }
  //! Hades: the picture-in-picture commentary of the disc that plays (CDiscPip), for the player
  //! information and the button that turns it on
  struct SDiscCommentary
  {
    unsigned int offered{0}; //!< how many can be turned on now
    unsigned int chosen{0}; //!< the one that is on, from 1; 0: none
    bool window{false}; //!< its window is on the screen
    bool sound{false}; //!< its sound is heard
    bool soundPasses{false}; //!< it is not: the film's sound passes through
    bool windowFell{false}; //!< its window was taken away, for the film to play as it should
  };
  void SetDiscCommentary(const SDiscCommentary& commentary);
  SDiscCommentary GetDiscCommentary();
  void SetVideoDAR(float dar);
  float GetVideoDAR();
  void SetVideoLiveBitRate(int bitRate);
  int GetVideoLiveBitRate();
  //! Hades: the average bitrate of the whole file that plays, in bits a second (KODI::VIDEOPLAYER::
  //! FileBitRate()); 0 where it is not known. Cleared with the rest by Reset().
  void SetFileBitRate(int64_t bitRate);
  int64_t GetFileBitRate();
  //! Hades: the source of the video that plays, as its player looked at it last: where it is, what
  //! its cache took from it so far (XFILE::SCacheStatus), what is held ahead, and the times that
  //! the playback stood because of it. For the player information (utils/PlaybackWatch.h), which
  //! makes the rates and the events out of it. Cleared with the rest by Reset().
  struct SSourceRead
  {
    KODI::UTILS::CONNECTION::Origin origin{KODI::UTILS::CONNECTION::Origin::UNKNOWN};
    bool counted{false}; //!< the cache counts what it takes from its source (bytes, waitMs)
    uint64_t bytes{0};
    uint64_t waitMs{0};
    int64_t forward{-1}; //!< bytes held ahead of the reader; -1: not known
    int64_t left{-1}; //!< bytes of the file after those; -1: not known
    int queueMs{0}; //!< held in the queues of the player
    bool waiting{false}; //!< the player waits for data now
    unsigned int looks{0}; //!< the times that the player looked: a seek that waits holds it too
    unsigned int outOfData{0}; //!< the times that it ran out of data while it played
    unsigned int resyncs{0}; //!< the times that it had to synchronise sound and picture again
  };
  void SetSourceRead(const SSourceRead& read);
  SSourceRead GetSourceRead();
  void SetVideoQueueLevel(int level);
  int GetVideoQueueLevel();
  void SetVideoQueueDataLevel(int level);
  int GetVideoQueueDataLevel();

  /*!
   * @brief Set if the video is interlaced in cache.
   * @param isInterlaced Set true when the video is interlaced
   */
  void SetVideoInterlaced(bool isInterlaced);

  /*!
   * @brief Check if the video is interlaced from cache
   * @return True if interlaced, otherwise false
   */
  bool IsVideoInterlaced();

  // Hades: a sink may stay open for silence, interface sounds or the previous video.
  // The ticket belongs to the selected stream, including while its codec change is queued.
  uint64_t BeginPlayerAudio(bool syncToDisplay = false);
  void SetPlayerAudioStarted(uint64_t ticket, bool started);
  uint64_t StartedPlayerAudio(bool* syncToDisplay = nullptr);

  // player audio info
  void SetAudioDecoderName(std::string name);
  std::string GetAudioDecoderName();
  void SetAudioChannels(std::string channels);
  std::string GetAudioChannels();
  void SetAudioSampleRate(int sampleRate);
  int GetAudioSampleRate();
  void SetAudioBitsPerSample(int bitsPerSample);
  int GetAudioBitsPerSample();
  void SetAudioLiveBitRate(int bitRate);
  int GetAudioLiveBitRate();
  void SetAudioQueueLevel(int level);
  int GetAudioQueueLevel();
  void SetAudioQueueDataLevel(int level);
  int GetAudioQueueDataLevel();

  //! Hades: what the audio stream says of its presentation, as far as it is known
  //! (cores/AudioEngine/Utils/AudioPresentation.h, read by CVideoPlayerAudio)
  struct SAudioPresentation
  {
    bool objects = false; //!< its object audio metadata is known (Dolby Atmos)
    int bedChannels = 0; //!< ... the channels of its beds
    std::string bedName; //!< ... and their layout ("7.1.2", "LFE"; empty without a bed)
    int dynamicObjects = 0; //!< ... and its dynamic objects
    std::optional<int> dialogueLevel; //!< AC-3, E-AC-3: the level of its dialogue, dBFS
    std::optional<int> dialnormGain; //!< DTS: its dialogue normalisation gain, dB
  };
  void SetAudioPresentation(SAudioPresentation presentation);
  SAudioPresentation GetAudioPresentation();
  //! Hades: what passthrough sends in place of the dialogue normalisation of the stream
  //! (audiooutput.hadesdialnorm, cores/AudioEngine/Utils/DialnormOverride.h), in the unit of the
  //! stream's own; nothing while it sends what the stream says
  void SetAudioDialnormSent(std::optional<int> sent);
  std::optional<int> GetAudioDialnormSent();

  // player subtitle info
  void SetSubtitleDecoderName(std::string name);
  std::string GetSubtitleDecoderName();

  // content info

  /*!
   * @brief Set the EDL edit list to cache.
   * @param editList The vector of edits to fill.
   */
  void SetEditList(const std::vector<EDL::Edit>& editList);

  /*!
   * @brief Get the EDL edit list in cache.
   * @return The EDL edits or an empty vector if no edits exist.
   */
  const std::vector<EDL::Edit>& GetEditList() const;

  /*!
   * @brief Set the list of cut markers in cache.
   * @return The list of cuts or an empty list if no cuts exist
   */
  void SetCuts(const std::vector<std::chrono::milliseconds>& cuts);

  /*!
   * @brief Get the list of cut markers from cache.
   * @return The list of cut markers or an empty vector if no cuts exist.
   */
  const std::vector<std::chrono::milliseconds>& GetCuts() const;

  /*!
   * @brief Set the list of scene markers in cache.
   * @return The list of scene markers or an empty list if no scene markers exist
   */
  void SetSceneMarkers(const std::vector<std::chrono::milliseconds>& sceneMarkers);

  /*!
   * @brief Get the list of scene markers markers from cache.
   * @return The list of scene markers or an empty vector if no scene exist.
   */
  const std::vector<std::chrono::milliseconds>& GetSceneMarkers() const;

  void SetChapters(const std::vector<std::pair<std::string, int64_t>>& chapters);

  /*!
   * @brief Get the chapter list in cache.
   * @return The list of chapters or an empty vector if no chapters exist.
   */
  const std::vector<std::pair<std::string, int64_t>>& GetChapters() const;

  /*!
   * \brief Set the list of bookmarks in cache.
   * \return The list of bookmarks or an empty list if no bookmarks exist
   */
  void SetBookmarks(const std::vector<std::chrono::milliseconds>& bookmarks);

  /*!
   * \brief Get the list of bookmarks from cache.
   * \return The list of bookmarks or an empty vector if no scene exist.
   */
  const std::vector<std::chrono::milliseconds>& GetBookmarks() const;

  // render info
  void SetRenderClockSync(bool enabled);
  bool IsRenderClockSync();

  // player states
  /*!
   * @brief Notifies the cache core that a seek operation has finished
   * @param offset - the seek offset
  */
  void SeekFinished(int64_t offset);

  void SetStateSeeking(bool active);
  bool IsSeeking();

  /*!
   * @brief Checks if a seek has been performed in the last provided seconds interval
   * @param lastSecondInterval - the last elapsed second interval to check for a seek operation
   * @return true if a seek was performed in the lastSecondInterval, false otherwise
  */
  bool HasPerformedSeek(int64_t lastSecondInterval) const;

  /*!
   * @brief Gets the last seek offset
   * @return the last seek offset
  */
  int64_t GetSeekOffSet() const;

  void SetSpeed(float tempo, float speed);
  float GetSpeed();
  float GetTempo();
  void SetFrameAdvance(bool fa);
  bool IsFrameAdvance();
  bool IsPlayerStateChanged();
  void SetGuiRender(bool gui);
  bool GetGuiRender();
  void SetVideoRender(bool video);
  bool GetVideoRender();
  void SetPlayTimes(time_t start, int64_t current, int64_t min, int64_t max);
  void GetPlayTimes(time_t &start, int64_t &current, int64_t &min, int64_t &max);

  /*!
   * \brief Get the start time
   *
   * For a typical video this will be zero. For live TV, this is a reference time
   * in units of time_t (UTC) from which time elapsed starts. Ideally this would
   * be the start of the tv show but can be any other time as well.
   */
  time_t GetStartTime();

  /*!
   * \brief Get the current time of playback
   *
   * This is the time elapsed, in ms, since the start time.
   */
  int64_t GetPlayTime();

  /*!
   * \brief Get the current percentage of playback if a playback buffer is available.
   *
   *  If there is no playback buffer, percentage will be 0.
   */
  float GetPlayPercentage();

  /*!
   * \brief Get the minimum time
   *
   * This will be zero for a typical video. With timeshift, this is the time,
   * in ms, that the player can go back. This can be before the start time.
   */
  int64_t GetMinTime();

  /*!
   * \brief Get the maximum time
   *
   * This is the maximum time, in ms, that the player can skip forward. For a
   * typical video, this will be the total length. For live TV without
   * timeshift this is zero, and for live TV with timeshift this will be the
   * buffer ahead.
   */
  int64_t GetMaxTime();

protected:
  std::atomic_bool m_hasAVInfoChanges = false;
  std::atomic<int> m_videoDropped{0}; //!< see SetVideoDropSkip()
  std::atomic<int> m_videoSkipped{0};

  CCriticalSection m_videoPlayerSection;
  struct SPlayerVideoInfo
  {
    std::string decoderName;
    bool isHwDecoder;
    bool stereoModeChanged;
    std::string deintMethod;
    std::string pixFormat;
    std::string stereoMode;
    std::string secondView; //!< Hades: SetVideoSecondView()
    std::string viewsHeldBy; //!< Hades: SetVideoViewsHeldBy()
    int viewsPace{1}; //!< Hades: SetVideoViewsPace()
    std::pair<int, int> eyeSize{}; //!< Hades: SetVideoEyeSize()
    int width;
    int height;
    float fps;
    float dar;
    bool m_isInterlaced;
    int liveBitRate;
    int64_t fileBitRate; //!< Hades: SetFileBitRate()
    SSourceRead sourceRead; //!< Hades: SetSourceRead()
    SDiscCommentary discCommentary; //!< Hades: SetDiscCommentary()
    int queueLevel;
    int queueDataLevel;
  } m_playerVideoInfo;

  CCriticalSection m_ownerSection;
  const IPlayer* m_playerOwner{nullptr};
  CCriticalSection m_audioPlayerSection;
  uint64_t m_audioTicket{0};
  bool m_audioStarted{false};
  bool m_audioSyncToDisplay{false};
  struct SPlayerAudioInfo
  {
    std::string decoderName;
    std::string channels;
    int sampleRate;
    int bitsPerSample;
    int liveBitRate;
    int queueLevel;
    int queueDataLevel;
    SAudioPresentation presentation;
    std::optional<int> dialnormSent;
  } m_playerAudioInfo;

  CCriticalSection m_subtitlePlayerSection;
  struct SPlayerSubtitleInfo
  {
    std::string m_decoderName;
  } m_playerSubtitleInfo;

  mutable CCriticalSection m_contentSection;
  struct SContentInfo
  {
  public:
    /*!
      * @brief Set the EDL edit list in cache.
      * @param editList the list of edits to store in cache
      */
    void SetEditList(const std::vector<EDL::Edit>& editList) { m_editList = editList; }

    /*!
      * @brief Get the EDL edit list in cache.
      * @return the list of edits in cache
      */
    const std::vector<EDL::Edit>& GetEditList() const { return m_editList; }

    /*!
      * @brief Save the list of cut markers in cache.
      * @param cuts the list of cut markers to store in cache
      */
    void SetCuts(const std::vector<std::chrono::milliseconds>& cuts) { m_cuts = cuts; }

    /*!
      * @brief Get the list of cut markers in cache.
      * @return the list of cut markers in cache
      */
    const std::vector<std::chrono::milliseconds>& GetCuts() const { return m_cuts; }

    /*!
      * @brief Save the list of scene markers in cache.
      * @param sceneMarkers the list of scene markers to store in cache
      */
    void SetSceneMarkers(const std::vector<std::chrono::milliseconds>& sceneMarkers)
    {
      m_sceneMarkers = sceneMarkers;
    }

    /*!
      * @brief Get the list of scene markers in cache.
      * @return the list of scene markers in cache
      */
    const std::vector<std::chrono::milliseconds>& GetSceneMarkers() const { return m_sceneMarkers; }

    /*!
      * @brief Save the chapter list in cache.
      * @param chapters the list of chapters to store in cache
      */
    void SetChapters(const std::vector<std::pair<std::string, int64_t>>& chapters)
    {
      m_chapters = chapters;
    }

    /*!
      * @brief Get the list of chapters in cache.
      * @return the list of chapters in cache
      */
    const std::vector<std::pair<std::string, int64_t>>& GetChapters() const { return m_chapters; }

    /*!
      * @brief Save the list of bookmarks in cache.
      * @param sceneMarkers the list of bookmarks to store in cache
      */
    void SetBookmarks(const std::vector<std::chrono::milliseconds>& bookmarks)
    {
      m_bookmarks = bookmarks;
    }

    /*!
      * \brief Get the list of bookmarks in cache.
      * \return the list of bookmarks in cache
      */
    const std::vector<std::chrono::milliseconds>& GetBookmarks() const { return m_bookmarks; }

    /*!
      * @brief Reset the content cache to the original values (all empty)
      */
    void Reset()
    {
      m_editList.clear();
      m_chapters.clear();
      m_cuts.clear();
      m_sceneMarkers.clear();
      m_bookmarks.clear();
    }

  private:
    /*!< list of EDL edits */
    std::vector<EDL::Edit> m_editList;
    /*!< name and position for chapters */
    std::vector<std::pair<std::string, int64_t>> m_chapters;
    /*!< position for EDL cuts */
    std::vector<std::chrono::milliseconds> m_cuts;
    /*!< position for EDL scene markers */
    std::vector<std::chrono::milliseconds> m_sceneMarkers;
    /*!< position for bookmarks */
    std::vector<std::chrono::milliseconds> m_bookmarks;
  } m_contentInfo;

  CCriticalSection m_renderSection;
  struct SRenderInfo
  {
    bool m_isClockSync;
  } m_renderInfo{};

  mutable CCriticalSection m_stateSection;
  bool m_playerStateChanged = false;
  struct SStateInfo
  {
    bool m_stateSeeking{false};
    bool m_renderGuiLayer{false};
    bool m_renderVideoLayer{false};
    float m_tempo{1.0f};
    float m_speed{1.0f};
    bool m_frameAdvance{false};
    /*! Time point of the last seek operation */
    std::chrono::time_point<std::chrono::system_clock> m_lastSeekTime{
        std::chrono::time_point<std::chrono::system_clock>{}};
    /*! Last seek offset */
    int64_t m_lastSeekOffset{0};
  } m_stateInfo;

  struct STimeInfo
  {
    time_t m_startTime;
    int64_t m_time;
    int64_t m_timeMax;
    int64_t m_timeMin;
  } m_timeInfo = {};
};
