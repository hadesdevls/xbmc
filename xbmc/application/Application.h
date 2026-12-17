/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "application/ApplicationComponents.h"
#include "application/ApplicationEnums.h"
#include "application/ApplicationPlayerCallback.h"
#include "application/ApplicationSettingsHandling.h"
#include "application/VideoPasses.h"
#include "guilib/IMsgTargetCallback.h"
#include "guilib/IWindowManagerCallback.h"
#include "messaging/IMessageTarget.h"
#include "playlists/PlayListTypes.h"
#include "threads/SystemClock.h"
#include "utils/GlobalsHandling.h"
#include "utils/Stopwatch.h"
#include "windowing/Resolution.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <vector>

class CGUIStallWatch;

class CAction;
class CApplicationMessageHandling;
class CBookmark;
class CFileItem;
class CFileItemList;
class CGUIComponent;
class CInertialScrollingHandler;
class CKey;
class CSeekHandler;
class CServiceManager;
class CSettingsComponent;
class CSplash;
class CWinSystemBase;

namespace ADDON
{
  class CSkinInfo;
  class IAddon;
  typedef std::shared_ptr<IAddon> AddonPtr;
  class CAddonInfo;
}

namespace ANNOUNCEMENT
{
  class CAnnouncementManager;
}

namespace MEDIA_DETECT
{
  class CAutorun;
}

namespace KODI::PLAYLIST
{
  class CPlayList;
}

namespace ActiveAE
{
  class CActiveAE;
}

namespace KODI::VIDEO
{
  class CVideoInfoScanner;
}

namespace MUSIC_INFO
{
  class CMusicInfoScanner;
}

class CApplication : public IWindowManagerCallback,
                     public IMsgTargetCallback,
                     public KODI::MESSAGING::IMessageTarget,
                     public CApplicationComponents,
                     public CApplicationPlayerCallback,
                     public CApplicationSettingsHandling
{
  friend class CApplicationMessageHandling;

public:

  // If playback time of current item is greater than this value, ACTION_PREV_ITEM will seek to start
  // of currently playing item, otherwise it will seek to start of the previous item in playlist
  static const unsigned int ACTION_PREV_ITEM_THRESHOLD = 3; // seconds;

  CApplication(void);
  ~CApplication(void) override;

  bool Create();
  bool Initialize();
  int Run();
  bool Cleanup();

  void FrameMove(bool processEvents, bool processGUI = true) override;
  void Render() override;

  /*!
   * \brief Hades diagnostics: the start and the end of a pass (process, frame move, render) of
   * the main loop, or of a nested loop (CGUIWindowManager::ProcessRenderLoop(): a modal dialog,
   * a busy wait, the close animation of a window). Time without a frame is logged when it is
   * long: a whole pass with its parts, or what the loop that holds a nested one did before,
   * between and after the passes of that one.
   * \param nested a pass of a nested loop
   * \param render whether the pass renders (not while the display saves power)
   * \return the start of the pass, for EndPass()
   */
  std::chrono::steady_clock::time_point BeginPass(bool nested, bool render);
  void EndPass(std::chrono::steady_clock::time_point start,
               std::chrono::steady_clock::time_point processed,
               std::chrono::steady_clock::time_point moved,
               bool nested,
               bool render);

  bool IsInitialized() const { return !m_bInitializing; }
  void DoneInitializing() { m_bInitializing = false; }
  bool IsStopping() const { return m_bStop; }

  bool CreateGUI();
  bool InitWindow(RESOLUTION res = RES_INVALID);

  bool SetExitCode(int exitCode);
  bool Stop(int exitCode);
  const std::string& CurrentFile();
  CFileItem& CurrentFileItem();
  std::shared_ptr<CFileItem> CurrentFileItemPtr();
  const CFileItem& CurrentUnstackedItem();
  bool OnMessage(CGUIMessage& message) override;
  std::string GetCurrentPlayer();

  int  GetMessageMask() override;
  void OnApplicationMessage(KODI::MESSAGING::ThreadMessage* pMsg) override;

  bool PlayMedia(CFileItem& item, const std::string& player, KODI::PLAYLIST::Id playlistId);
  bool ProcessAndStartPlaylist(const std::string& strPlayList,
                               KODI::PLAYLIST::CPlayList& playlist,
                               KODI::PLAYLIST::Id playlistId,
                               int track = 0);
  bool PlayFile(CFileItem item, const std::string& player, bool bRestart = false);
  void StopPlaying();
  void Restart(bool bSamePosition = true);
  void DelayedPlayerRestart();
  void CheckDelayedPlayerRestart();
  bool IsPlayingFullScreenVideo() const;
  bool IsFullScreen();
  bool OnAction(const CAction &action);
  void CloseNetworkShares();

  void ConfigureAndEnableAddons();
  void ShowAppMigrationMessage();
  void Process() override;
  void ProcessSlow();
  /*!
   \brief Returns the total time in fractional seconds of the currently playing media

   Beware that this method returns fractional seconds whereas IPlayer::GetTotalTime() returns milliseconds.
   */
  double GetTotalTime() const;
  /*!
   \brief Returns the current time in fractional seconds of the currently playing media

   Beware that this method returns fractional seconds whereas IPlayer::GetTime() returns milliseconds.
   */
  double GetTime() const;
  float GetPercentage() const;

  // Get the percentage of data currently cached/buffered (aq/vq + FileCache) from the input stream if applicable.
  float GetCachePercentage() const;

  void SeekPercentage(float percent);
  void SeekTime( double dTime = 0.0 );

  void UpdateLibraries();

  void UpdateCurrentPlayArt();

  bool ExecuteXBMCAction(std::string action, const std::shared_ptr<CGUIListItem>& item = NULL);

  bool WasPlaybackCancelled() const { return m_cancelPlayback; }

#ifdef HAS_OPTICAL_DRIVE
  std::unique_ptr<MEDIA_DETECT::CAutorun> m_Autorun;
#endif

  std::string m_strPlayListFile;

  bool IsAppFocused() const { return m_AppFocused; }

  bool GetRenderGUI() const override;

  bool SetLanguage(const std::string &strLanguage);
  bool LoadLanguage(bool reload);

  void SetLoggingIn(bool switchingProfiles);

  std::unique_ptr<CServiceManager> m_ServiceManager;

  /*!
  \brief Locks calls from outside kodi (e.g. python) until framemove is processed.
  */
  void LockFrameMoveGuard();

  /*!
  \brief Unlocks calls from outside kodi (e.g. python).
  */
  void UnlockFrameMoveGuard();

  /*!
  \brief Stops the service add-ons, letting calls from outside kodi through until they have
  stopped. Call it without holding a lock those calls may need, such as the profile lock.
  */
  void StopServiceAddons();

protected:
  bool OnSettingsSaving() const override;
  void PlaybackCleanup();

  void SetCurrentFileItem(std::shared_ptr<CFileItem> item) { m_itemCurrentFile = std::move(item); }

  void ResetPlayerEvent() { m_playerEvent.Reset(); }

  std::shared_ptr<ANNOUNCEMENT::CAnnouncementManager> m_pAnnouncementManager;
  std::unique_ptr<CGUIComponent> m_pGUI;
  std::unique_ptr<CWinSystemBase> m_pWinSystem;
  std::unique_ptr<ActiveAE::CActiveAE> m_pActiveAE;
  std::shared_ptr<CApplicationMessageHandling> m_pMsgHandling;

  // timer information
  CStopWatch m_restartPlayerTimer;
  CStopWatch m_frameTime;
  CStopWatch m_slowTimer;
  XbmcThreads::EndTime<> m_guiRefreshTimer;

  std::string m_prevMedia;
  bool m_bInitializing = true;

  int m_nextPlaylistItem = -1;
  bool m_cancelPlayback{false};

  std::chrono::time_point<std::chrono::steady_clock> m_lastRenderTime;
  bool m_skipGuiRender = false;

  // see BeginPass(); used by the thread of the main loop only
  bool SlowPassReportDue(std::chrono::steady_clock::time_point now,
                         std::chrono::steady_clock::duration waited);
  void ReportFrameGap(std::chrono::steady_clock::time_point now,
                      std::chrono::steady_clock::duration gap,
                      const char* where);
  std::chrono::steady_clock::time_point m_passMark; //!< the last start or end of a pass
  unsigned int m_passDepth = 0; //!< passes that are open (a nested loop runs inside one)
  std::chrono::steady_clock::time_point m_passLogged;
  unsigned int m_passesUnreported = 0;
  std::unique_ptr<CGUIStallWatch> m_stallWatch; //!< says where this thread is when it makes no pass

  /*!
   * \brief Hades diagnostics: how the interface went in the last minute, logged when it was slow
   *
   * The lines of BeginPass() and EndPass() are only for waits of 300 ms or more, and the pointer
   * of Kodi is drawn by the interface, so waits shorter than that, which make the pointer and the
   * interface stutter, left nothing in the log. Once a minute, when there were any, one line says
   * how many passes took 50 ms or more with no video playing (a video paces the loop itself and
   * has its own figures), how long the interface let add-ons call into it in FrameMove() (Python
   * calls that touch the interface wait for that, and the interface waits for them), and how many
   * motions of the mouse were left for the one after them (MouseMotionMerge.h).
   * Used by the thread of the main loop only.
   */
  struct Fluency
  {
    std::chrono::steady_clock::time_point since; //!< the start of the minute
    unsigned int slowPasses = 0; //!< passes or gaps of 50 ms or more, no video playing
    unsigned int verySlowPasses = 0; //!< of them, those of 100 ms or more
    long long longestMs = 0;
    std::string longestWindows;
    unsigned int addonEntries = 0; //!< times FrameMove() let calls of add-ons in
    long long addonMs = 0; //!< the time the interface waited for them there
    long long addonLongestMs = 0;
    //! Hades: with a video playing, the passes over 1.5 refresh periods (VideoPasses.h)
    CVideoPasses video;
  };
  Fluency m_fluency;
  //! (Hades: processMs, frameMoveMs, renderMs: how the time of the pass went, -1 when not known)
  void CountPassForFluency(std::chrono::steady_clock::time_point now,
                           std::chrono::steady_clock::duration took,
                           long long processMs = -1,
                           long long frameMoveMs = -1,
                           long long renderMs = -1);
  void ReportFluency(std::chrono::steady_clock::time_point now);

  std::unique_ptr<MUSIC_INFO::CMusicInfoScanner> m_musicInfoScanner;

  std::unique_ptr<CInertialScrollingHandler> m_pInertialScrollingHandler;

  std::vector<std::shared_ptr<ADDON::CAddonInfo>>
      m_incompatibleAddons; /*!< Result of addon migration (incompatible addon infos) */

public:
  std::atomic<bool> m_bStop{false};
  bool m_AppFocused{true};

private:
  void PrintStartupLog();
  void ResetCurrentItem();

  mutable CCriticalSection m_critSection; /*!< critical section for all changes to this class, except for changes to triggers */

  friend class CFrameMoveGuardExit; //!< Hades: lets the guard go while the main thread waits
  CCriticalSection m_frameMoveGuard;              /*!< critical section for synchronizing GUI actions from inside and outside (python) */
  bool m_frameMoveGuardReleased{false}; /*!< StopServiceAddons() has released m_frameMoveGuard */
  std::atomic_uint m_WaitingExternalCalls;        /*!< counts threads which are waiting to be processed in FrameMove */
  unsigned int m_ProcessedExternalCalls = 0;      /*!< counts calls which are processed during one "door open" cycle in FrameMove */
  unsigned int m_ProcessedExternalDecay = 0;      /*!< counts to close door after a few frames of no python activity */
  int m_ExitCode{EXITCODE_QUIT};
  bool m_ExitCodeSet = false;
  std::shared_ptr<CFileItem> m_itemCurrentFile; //!< Currently playing file
  CEvent m_playerEvent;
};

XBMC_GLOBAL_REF(CApplication,g_application);
#define g_application XBMC_GLOBAL_USE(CApplication)
