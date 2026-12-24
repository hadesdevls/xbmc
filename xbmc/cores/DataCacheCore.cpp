/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DataCacheCore.h"

#include "ServiceBroker.h"
#include "cores/EdlEdit.h"
#include "utils/HadesPlayerInfo.h"

#include <chrono>
#include <mutex>
#include <utility>

CDataCacheCore::CDataCacheCore()
  : m_playerVideoInfo{}, m_playerAudioInfo{}, m_contentInfo{}, m_stateInfo{}
{
}

CDataCacheCore::~CDataCacheCore() = default;

CDataCacheCore& CDataCacheCore::GetInstance()
{
  return CServiceBroker::GetDataCacheCore();
}

void CDataCacheCore::Reset()
{
  ResetForPlayer(nullptr);
}

void CDataCacheCore::SetPlayerOwner(const IPlayer* player)
{
  std::unique_lock lock(m_ownerSection);
  // Non-owning identity only. The application clears it before giving up its reference.
  m_playerOwner = player;
}

bool CDataCacheCore::ResetForPlayer(const IPlayer* player)
{
  // A player held by a second thread closes again in its destructor. By then another
  // player may already have filled this cache, including the first audio packet.
  std::unique_lock ownerLock(m_ownerSection);
  if (player && m_playerOwner && player != m_playerOwner)
    return false;

  BeginPlayerAudio();
  ResetAudioCache();
  {
    std::unique_lock lock(m_stateSection);
    m_stateInfo = {};
    m_timeInfo = {};
    m_playerStateChanged = false;
  }
  {
    std::unique_lock lock(m_videoPlayerSection);
    m_playerVideoInfo = {};
  }
  m_hasAVInfoChanges = false;
  {
    std::unique_lock lock(m_renderSection);
    m_renderInfo = {};
  }
  {
    std::unique_lock lock(m_contentSection);
    m_contentInfo.Reset();
  }
  return true;
}

uint64_t CDataCacheCore::BeginPlayerAudio(bool syncToDisplay)
{
  std::unique_lock lock(m_audioPlayerSection);
  m_audioStarted = false;
  m_audioSyncToDisplay = syncToDisplay;
  if (++m_audioTicket == 0)
    ++m_audioTicket; // zero always means that no stream owns the output
  return m_audioTicket;
}

void CDataCacheCore::SetPlayerAudioStarted(uint64_t ticket, bool started)
{
  std::unique_lock lock(m_audioPlayerSection);
  if (ticket == m_audioTicket)
    m_audioStarted = started;
}

uint64_t CDataCacheCore::StartedPlayerAudio(bool* syncToDisplay)
{
  std::unique_lock lock(m_audioPlayerSection);
  if (syncToDisplay)
    *syncToDisplay = m_audioStarted && m_audioSyncToDisplay;
  return m_audioStarted ? m_audioTicket : 0;
}

// ActiveAE can clear the format when reopening its sink for the same stream.
// The stream still owns its ticket, including while playback is paused.
void CDataCacheCore::ResetAudioCache()
{
  {
    std::unique_lock lock(m_audioPlayerSection);
    m_playerAudioInfo = {};
  }
}

bool CDataCacheCore::HasAVInfoChanges()
{
  bool ret = m_hasAVInfoChanges;
  m_hasAVInfoChanges = false;
  return ret;
}

void CDataCacheCore::SignalVideoInfoChange()
{
  m_hasAVInfoChanges = true;
}

void CDataCacheCore::SignalAudioInfoChange()
{
  m_hasAVInfoChanges = true;
}

void CDataCacheCore::SignalSubtitleInfoChange()
{
  m_hasAVInfoChanges = true;
}

void CDataCacheCore::SetVideoDecoderName(std::string name, bool isHw)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.decoderName = std::move(name);
  m_playerVideoInfo.isHwDecoder = isHw;
}

std::string CDataCacheCore::GetVideoDecoderName()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.decoderName;
}

bool CDataCacheCore::IsVideoHwDecoder()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.isHwDecoder;
}


void CDataCacheCore::SetVideoDeintMethod(std::string method)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.deintMethod = std::move(method);
}

std::string CDataCacheCore::GetVideoDeintMethod()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.deintMethod;
}

void CDataCacheCore::SetVideoPixelFormat(std::string pixFormat)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.pixFormat = std::move(pixFormat);
}

std::string CDataCacheCore::GetVideoPixelFormat()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.pixFormat;
}

void CDataCacheCore::SetVideoStereoMode(std::string mode)
{
  std::unique_lock lock(m_videoPlayerSection);

  if (m_playerVideoInfo.stereoMode != mode)
  {
    m_playerVideoInfo.stereoMode = std::move(mode);
    m_playerVideoInfo.stereoModeChanged = true;
  }
}

std::string CDataCacheCore::GetVideoStereoMode()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.stereoMode;
}

bool CDataCacheCore::ConsumeVideoStereoModeChange(const std::string& mode)
{
  std::unique_lock lock(m_videoPlayerSection);
  return m_playerVideoInfo.stereoMode == mode &&
         std::exchange(m_playerVideoInfo.stereoModeChanged, false);
}

void CDataCacheCore::SetVideoEyeSize(int width, int height)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.eyeSize = {width, height};
}

std::pair<int, int> CDataCacheCore::GetVideoEyeSize()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.eyeSize;
}

void CDataCacheCore::SetVideoSecondView(std::string why)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.secondView = std::move(why);
}

void CDataCacheCore::SetVideoViewsHeldBy(std::string stage)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.viewsHeldBy = std::move(stage);
}

void CDataCacheCore::SetVideoViewsPace(int every)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.viewsPace = every;
}

std::string CDataCacheCore::GetVideoSecondView()
{
  std::unique_lock lock(m_videoPlayerSection);

  return KODI::UTILS::PLAYERINFO::ViewsWord(
      m_playerVideoInfo.secondView, m_playerVideoInfo.viewsHeldBy, m_playerVideoInfo.viewsPace);
}

void CDataCacheCore::SetVideoDimensions(int width, int height)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.width = width;
  m_playerVideoInfo.height = height;
}

int CDataCacheCore::GetVideoWidth()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.width;
}

int CDataCacheCore::GetVideoHeight()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.height;
}

void CDataCacheCore::SetVideoLiveBitRate(int bitRate)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.liveBitRate = bitRate;
}

int CDataCacheCore::GetVideoLiveBitRate()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.liveBitRate;
}

void CDataCacheCore::SetFileBitRate(int64_t bitRate)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.fileBitRate = bitRate;
}

int64_t CDataCacheCore::GetFileBitRate()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.fileBitRate;
}

void CDataCacheCore::SetSourceRead(const SSourceRead& read)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.sourceRead = read;
}

CDataCacheCore::SSourceRead CDataCacheCore::GetSourceRead()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.sourceRead;
}

void CDataCacheCore::SetVideoQueueLevel(int level)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.queueLevel = level;
}

int CDataCacheCore::GetVideoQueueLevel()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.queueLevel;
}

void CDataCacheCore::SetVideoQueueDataLevel(int level)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.queueDataLevel = level;
}

int CDataCacheCore::GetVideoQueueDataLevel()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.queueDataLevel;
}

void CDataCacheCore::SetVideoFps(float fps)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.fps = fps;
}

float CDataCacheCore::GetVideoFps()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.fps;
}

void CDataCacheCore::SetDiscCommentary(const SDiscCommentary& commentary)
{
  std::unique_lock lock(m_videoPlayerSection);
  m_playerVideoInfo.discCommentary = commentary;
}

CDataCacheCore::SDiscCommentary CDataCacheCore::GetDiscCommentary()
{
  std::unique_lock lock(m_videoPlayerSection);
  return m_playerVideoInfo.discCommentary;
}

void CDataCacheCore::SetVideoDAR(float dar)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.dar = dar;
}

float CDataCacheCore::GetVideoDAR()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.dar;
}

void CDataCacheCore::SetVideoInterlaced(bool isInterlaced)
{
  std::unique_lock lock(m_videoPlayerSection);
  m_playerVideoInfo.m_isInterlaced = isInterlaced;
}

bool CDataCacheCore::IsVideoInterlaced()
{
  std::unique_lock lock(m_videoPlayerSection);
  return m_playerVideoInfo.m_isInterlaced;
}

// player audio info
void CDataCacheCore::SetAudioDecoderName(std::string name)
{
  std::unique_lock lock(m_audioPlayerSection);

  m_playerAudioInfo.decoderName = std::move(name);
}

std::string CDataCacheCore::GetAudioDecoderName()
{
  std::unique_lock lock(m_audioPlayerSection);

  return m_playerAudioInfo.decoderName;
}

void CDataCacheCore::SetAudioChannels(std::string channels)
{
  std::unique_lock lock(m_audioPlayerSection);

  m_playerAudioInfo.channels = std::move(channels);
}

std::string CDataCacheCore::GetAudioChannels()
{
  std::unique_lock lock(m_audioPlayerSection);

  return m_playerAudioInfo.channels;
}

void CDataCacheCore::SetAudioSampleRate(int sampleRate)
{
  std::unique_lock lock(m_audioPlayerSection);

  m_playerAudioInfo.sampleRate = sampleRate;
}

int CDataCacheCore::GetAudioSampleRate()
{
  std::unique_lock lock(m_audioPlayerSection);

  return m_playerAudioInfo.sampleRate;
}

void CDataCacheCore::SetAudioBitsPerSample(int bitsPerSample)
{
  std::unique_lock lock(m_audioPlayerSection);

  m_playerAudioInfo.bitsPerSample = bitsPerSample;
}

int CDataCacheCore::GetAudioBitsPerSample()
{
  std::unique_lock lock(m_audioPlayerSection);

  return m_playerAudioInfo.bitsPerSample;
}

// player subtitle info
void CDataCacheCore::SetSubtitleDecoderName(std::string name)
{
  std::unique_lock lock(m_subtitlePlayerSection);

  m_playerSubtitleInfo.m_decoderName = std::move(name);
}

std::string CDataCacheCore::GetSubtitleDecoderName()
{
  std::unique_lock lock(m_subtitlePlayerSection);

  return m_playerSubtitleInfo.m_decoderName;
}

void CDataCacheCore::SetAudioPresentation(SAudioPresentation presentation)
{
  std::unique_lock lock(m_audioPlayerSection);

  m_playerAudioInfo.presentation = std::move(presentation);
}

CDataCacheCore::SAudioPresentation CDataCacheCore::GetAudioPresentation()
{
  std::unique_lock lock(m_audioPlayerSection);

  return m_playerAudioInfo.presentation;
}

void CDataCacheCore::SetAudioDialnormSent(std::optional<int> sent)
{
  std::unique_lock lock(m_audioPlayerSection);

  m_playerAudioInfo.dialnormSent = sent;
}

std::optional<int> CDataCacheCore::GetAudioDialnormSent()
{
  std::unique_lock lock(m_audioPlayerSection);

  return m_playerAudioInfo.dialnormSent;
}

void CDataCacheCore::SetAudioLiveBitRate(int bitRate)
{
  std::unique_lock lock(m_audioPlayerSection);

  m_playerAudioInfo.liveBitRate = bitRate;
}

int CDataCacheCore::GetAudioLiveBitRate()
{
  std::unique_lock lock(m_audioPlayerSection);

  return m_playerAudioInfo.liveBitRate;
}

void CDataCacheCore::SetAudioQueueLevel(int level)
{
  std::unique_lock lock(m_audioPlayerSection);

  m_playerAudioInfo.queueLevel = level;
}

int CDataCacheCore::GetAudioQueueLevel()
{
  std::unique_lock lock(m_audioPlayerSection);

  return m_playerAudioInfo.queueLevel;
}

void CDataCacheCore::SetAudioQueueDataLevel(int level)
{
  std::unique_lock lock(m_audioPlayerSection);

  m_playerAudioInfo.queueDataLevel = level;
}

int CDataCacheCore::GetAudioQueueDataLevel()
{
  std::unique_lock lock(m_audioPlayerSection);

  return m_playerAudioInfo.queueDataLevel;
}

void CDataCacheCore::SetEditList(const std::vector<EDL::Edit>& editList)
{
  std::unique_lock lock(m_contentSection);
  m_contentInfo.SetEditList(editList);
}

const std::vector<EDL::Edit>& CDataCacheCore::GetEditList() const
{
  std::unique_lock lock(m_contentSection);
  return m_contentInfo.GetEditList();
}

void CDataCacheCore::SetCuts(const std::vector<std::chrono::milliseconds>& cuts)
{
  std::unique_lock lock(m_contentSection);
  m_contentInfo.SetCuts(cuts);
}

const std::vector<std::chrono::milliseconds>& CDataCacheCore::GetCuts() const
{
  std::unique_lock lock(m_contentSection);
  return m_contentInfo.GetCuts();
}

void CDataCacheCore::SetSceneMarkers(const std::vector<std::chrono::milliseconds>& sceneMarkers)
{
  std::unique_lock lock(m_contentSection);
  m_contentInfo.SetSceneMarkers(sceneMarkers);
}

const std::vector<std::chrono::milliseconds>& CDataCacheCore::GetSceneMarkers() const
{
  std::unique_lock lock(m_contentSection);
  return m_contentInfo.GetSceneMarkers();
}

void CDataCacheCore::SetChapters(const std::vector<std::pair<std::string, int64_t>>& chapters)
{
  std::unique_lock lock(m_contentSection);
  m_contentInfo.SetChapters(chapters);
}

const std::vector<std::pair<std::string, int64_t>>& CDataCacheCore::GetChapters() const
{
  std::unique_lock lock(m_contentSection);
  return m_contentInfo.GetChapters();
}

void CDataCacheCore::SetBookmarks(const std::vector<std::chrono::milliseconds>& bookmarks)
{
  std::unique_lock lock(m_contentSection);
  m_contentInfo.SetBookmarks(bookmarks);
}

const std::vector<std::chrono::milliseconds>& CDataCacheCore::GetBookmarks() const
{
  std::unique_lock lock(m_contentSection);
  return m_contentInfo.GetBookmarks();
}

void CDataCacheCore::SetRenderClockSync(bool enable)
{
  std::unique_lock lock(m_renderSection);

  m_renderInfo.m_isClockSync = enable;
}

bool CDataCacheCore::IsRenderClockSync()
{
  std::unique_lock lock(m_renderSection);

  return m_renderInfo.m_isClockSync;
}

// player states
void CDataCacheCore::SeekFinished(int64_t offset)
{
  std::unique_lock lock(m_stateSection);
  m_stateInfo.m_lastSeekTime = std::chrono::system_clock::now();
  m_stateInfo.m_lastSeekOffset = offset;
}

int64_t CDataCacheCore::GetSeekOffSet() const
{
  std::unique_lock lock(m_stateSection);
  return m_stateInfo.m_lastSeekOffset;
}

bool CDataCacheCore::HasPerformedSeek(int64_t lastSecondInterval) const
{
  std::unique_lock lock(m_stateSection);
  if (m_stateInfo.m_lastSeekTime == std::chrono::time_point<std::chrono::system_clock>{})
  {
    return false;
  }
  return (std::chrono::system_clock::now() - m_stateInfo.m_lastSeekTime) <
         std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::duration<int64_t>(lastSecondInterval));
}

void CDataCacheCore::SetStateSeeking(bool active)
{
  std::unique_lock lock(m_stateSection);

  if (m_stateInfo.m_stateSeeking == active)
    return;

  m_stateInfo.m_stateSeeking = active;
  m_playerStateChanged = true;
}

bool CDataCacheCore::IsSeeking()
{
  std::unique_lock lock(m_stateSection);

  return m_stateInfo.m_stateSeeking;
}

void CDataCacheCore::SetSpeed(float tempo, float speed)
{
  std::unique_lock lock(m_stateSection);

  m_stateInfo.m_tempo = tempo;
  m_stateInfo.m_speed = speed;
}

float CDataCacheCore::GetSpeed()
{
  std::unique_lock lock(m_stateSection);

  return m_stateInfo.m_speed;
}

float CDataCacheCore::GetTempo()
{
  std::unique_lock lock(m_stateSection);

  return m_stateInfo.m_tempo;
}

void CDataCacheCore::SetFrameAdvance(bool fa)
{
  std::unique_lock lock(m_stateSection);

  m_stateInfo.m_frameAdvance = fa;
}

bool CDataCacheCore::IsFrameAdvance()
{
  std::unique_lock lock(m_stateSection);

  return m_stateInfo.m_frameAdvance;
}

bool CDataCacheCore::IsPlayerStateChanged()
{
  std::unique_lock lock(m_stateSection);

  bool ret(m_playerStateChanged);
  m_playerStateChanged = false;

  return ret;
}

void CDataCacheCore::SetGuiRender(bool gui)
{
  std::unique_lock lock(m_stateSection);

  m_stateInfo.m_renderGuiLayer = gui;
  m_playerStateChanged = true;
}

bool CDataCacheCore::GetGuiRender()
{
  std::unique_lock lock(m_stateSection);

  return m_stateInfo.m_renderGuiLayer;
}

void CDataCacheCore::SetVideoRender(bool video)
{
  std::unique_lock lock(m_stateSection);

  m_stateInfo.m_renderVideoLayer = video;
  m_playerStateChanged = true;
}

bool CDataCacheCore::GetVideoRender()
{
  std::unique_lock lock(m_stateSection);

  return m_stateInfo.m_renderVideoLayer;
}

void CDataCacheCore::SetPlayTimes(time_t start, int64_t current, int64_t min, int64_t max)
{
  std::unique_lock lock(m_stateSection);
  m_timeInfo.m_startTime = start;
  m_timeInfo.m_time = current;
  m_timeInfo.m_timeMin = min;
  m_timeInfo.m_timeMax = max;
}

void CDataCacheCore::GetPlayTimes(time_t &start, int64_t &current, int64_t &min, int64_t &max)
{
  std::unique_lock lock(m_stateSection);
  start = m_timeInfo.m_startTime;
  current = m_timeInfo.m_time;
  min = m_timeInfo.m_timeMin;
  max = m_timeInfo.m_timeMax;
}

time_t CDataCacheCore::GetStartTime()
{
  std::unique_lock lock(m_stateSection);
  return m_timeInfo.m_startTime;
}

int64_t CDataCacheCore::GetPlayTime()
{
  std::unique_lock lock(m_stateSection);
  return m_timeInfo.m_time;
}

int64_t CDataCacheCore::GetMinTime()
{
  std::unique_lock lock(m_stateSection);
  return m_timeInfo.m_timeMin;
}

int64_t CDataCacheCore::GetMaxTime()
{
  std::unique_lock lock(m_stateSection);
  return m_timeInfo.m_timeMax;
}

float CDataCacheCore::GetPlayPercentage()
{
  std::unique_lock lock(m_stateSection);

  // Note: To calculate accurate percentage, all time data must be consistent,
  //       which is the case for data cache core. Calculation can not be done
  //       outside of data cache core or a possibility to lock the data cache
  //       core from outside would be needed.
  int64_t iTotalTime = m_timeInfo.m_timeMax - m_timeInfo.m_timeMin;
  if (iTotalTime <= 0)
    return 0;

  return m_timeInfo.m_time * 100 / static_cast<float>(iTotalTime);
}
