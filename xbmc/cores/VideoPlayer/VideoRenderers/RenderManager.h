/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDClock.h"
#include "DebugRenderer.h"
#include "cores/VideoPlayer/BufferWait.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/OverlaySelection.h"
#include "cores/VideoPlayer/SeekTrace.h"
#include "cores/VideoPlayer/VideoRenderers/ActiveAreaZoom.h"
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "cores/VideoPlayer/VideoRenderers/OverlayRenderer.h"
#include "cores/VideoPlayer/VideoRenderers/StartSkips.h"
#include "cores/VideoPlayer/VideoRenderers/StereoDepthMeter.h"
#include "cores/VideoPlayer/VideoRenderers/VsyncPhase.h"
#include "cores/VideoSettings.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "threads/SystemClock.h"
#include "utils/Geometry.h"
#include "windowing/Resolution.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "PlatformDefs.h"

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{
class CCaptureBlit;
}
} // namespace RENDERING
} // namespace KODI

struct VideoPicture;

class CWinRenderer;
class CLinuxRenderer;
class CLinuxRendererGL;
class CLinuxRendererGLES;
class CRenderManager;

class IRenderMsg
{
  friend CRenderManager;
public:
  virtual ~IRenderMsg() = default;
protected:
  virtual void VideoParamsChange() = 0;
  virtual void GetDebugInfo(std::string &audio, std::string &video, std::string &general) = 0;
  virtual void UpdateClockSync(bool enabled) = 0;
  virtual void UpdateRenderInfo(CRenderInfo &info) = 0;
  virtual void UpdateRenderBuffers(int queued, int discard, int free) = 0;
  virtual void UpdateGuiRender(bool gui) = 0;
  virtual void UpdateVideoRender(bool video) = 0;
  virtual CVideoSettings GetVideoSettings() const = 0;

  /*!
   * \brief The shift the disc asks the subtitle plane to carry for the frame at \p pts.
   *
   * A Blu-ray 3D title places its subtitles in depth by shifting the plane one way for the
   * left eye and the other for the right, by an amount it varies as the scene does. The
   * answer is in the video's own pixels, and 0 is a depth like any other - the subtitle
   * sitting at the screen for that frame. Anything with no depth of its own answers
   * nothing, which is what leaves the subtitles.stereoscopicdepth setting in charge.
   */
  virtual std::optional<int> GetSubtitlePlaneOffset(double pts) { return std::nullopt; }
  /*!
   * \brief Hades: whether the subtitles being shown are placed in depth by the title (a Blu-ray 3D
   *        that carries their offset sequence): then nothing else places them, also for a frame the
   *        title says nothing about (GetSubtitlePlaneOffset()), and the depth measured from the
   *        picture is not used for them.
   */
  virtual bool SubtitleDepthFromDisc() { return false; }
};

class CRenderManager
{
public:
  CRenderManager(CDVDClock &clock, IRenderMsg *player);
  virtual ~CRenderManager();

  // Functions called from render thread
  void GetVideoRect(CRect& source, CRect& dest, CRect& view) const;
  float GetAspectRatio() const;
  unsigned int GetOrientation() const;
  void FrameMove();
  void FrameWait(std::chrono::milliseconds duration);
  void Render(bool clear, DWORD flags = 0, DWORD alpha = 255, bool gui = true);
  bool CompositeVideoCapture(KODI::RENDERING::CAPTURE::CaptureResult& result);

  RESOLUTION GetResolution();
  void UpdateResolution();
  //! Hades: the video is 3D (its stereo mode, read under m_statelock)
  bool StereoVideo() const;
  void TriggerUpdateResolution(float fps, int width, int height, std::string &stereomode,
                               bool nativeDV = false, bool progressive = false);
  //! A new stream is for native Dolby Vision output: its display mode is a transport mode for
  //! the whole stream (see Configure()).
  void SetNativeDVStream(bool nativeDV)
  {
    m_nativeDVRate = nativeDV;
    m_nativeDVIntent = nativeDV ? 1 : 0;
  }
  //! Hades: what the video of the current file is, for the whole-number multiples of its frame
  //! rate in the whitelist (WholeMultiple.h): told by VideoPlayer for each video stream that opens,
  //! and only made worse within the file (WholeMultipleVideoNext()); not known from NewFile() on
  void SetWholeMultipleVideo(KODI::WINDOWING::WholeMultipleVideo video);
  KODI::WINDOWING::WholeMultipleVideo GetWholeMultipleVideo() const { return m_wholeVideo; }
  //! A new file starts (VideoPlayer, before its streams open; a file that is opened while another
  //! still plays reuses the video stream): its first stream or picture sets whether it is
  //! progressive again, and its first
  //! choice of display mode is free again (see UpdateProgressive() and UpdateResolution()).
  //! Hades: the Dolby Vision intent of the file before is gone with it, and the one of this file
  //! is not known until its video stream opens (SetNativeDVStream()): until then the size that
  //! is chosen without the adjustment of the refresh rate is not chosen (UpdateResolution()).
  void NewFile();
  //! Hades: the player handled a seek (not one of trick play): its line in the log is written
  //! with the first frame added after now that is chosen for the screen (CSeekTrace). Player thread.
  void SeekHandled(const CSeekTrace::Seek& seek);
  void SetViewMode(int iViewMode);
  void PreInit();
  void UnInit();
  bool Flush(bool wait, bool saveBuffers);
  bool IsConfigured() const;
  //! Hades: what the thread that presents the pictures was doing, for a wait in vain of the thread
  //! of the video for a buffer (BufferWait.h; facts.waitedMs set by the caller). Never waits for a
  //! configure in progress (that is told as not configured).
  void PresenterFacts(KODI::VIDEOPLAYER::BufferWaitFacts& facts);
  void ToggleDebug();
  void ToggleDebugVideo();

  /*!
   * \brief Set the subtitle vertical position,
   * it depends on current screen resolution
   * \param value The subtitle position in pixels
   * \param save If true, the value will be saved to resolution info
   */
  void SetSubtitleVerticalPosition(const int value, bool save);

  // Functions called from GUI
  bool Supports(ERENDERFEATURE feature) const;
  bool Supports(ESCALINGMETHOD method) const;

  //! the pictures skipped while the video plays (Hades: not those left out before its first one was
  //! shown, m_startSkips)
  int GetSkippedFrames() const { return m_QueueSkip.load(std::memory_order_relaxed); }

  //! progressive: the stream is progressive (CDVDStreamInfo::progressive) and no picture of it
  //! was marked as interlaced; a change re-chooses the display mode, as a change of fps does
  //! lookAhead (Hades): the pictures more that the decoder keeps for HDR10 measured further ahead,
  //! queued where the renderer maps the video by its scene (SceneAhead.h)
  bool Configure(const VideoPicture& picture,
                 float fps,
                 unsigned int orientation,
                 int buffers = 0,
                 bool progressive = false,
                 int lookAhead = 0);
  bool AddVideoPicture(const VideoPicture& picture, volatile std::atomic_bool& bStop, EINTERLACEMETHOD deintMethod, bool wait);
  void AddOverlay(std::shared_ptr<CDVDOverlay> o, double pts);
  /*!
   * \brief Hades: the overlays of the next picture as picked (OverlaySelection.h): those it shows
   *        are added as AddOverlay() adds each, and the pick is kept with the picture, which picks
   *        again while it is held for the screen and the clock stands (RefreshOverlaysInPause())
   */
  void AddOverlays(KODI::VIDEOPLAYER::OverlayPick pick);
  /*!
   * \brief Hades: the overlays of the player, and whether subtitles are shown and their delay, as
   *        it sets them (any thread): a picture held for the screen while the clock stands shows
   *        what they say now (OverlaySelection.h)
   */
  void SetOverlayContainer(CDVDOverlayContainer* container);
  void SetSubtitlesShown(bool on);
  void SetSubtitleDelay(double delay);
  KODI::VIDEOPLAYER::SubtitleChoice SubtitleChoiceNow() const;
  /*!
   * \brief Hades: a disc's menu composition (a group) to draw while no video is configured - a
   *        BD-J screen with no playlist, which a player shows over black - or nullptr. Drawn
   *        full screen in the fullscreen video window only. Player thread; cheap when unchanged.
   *        A change marks the GUI dirty on the thread of the interface (FrameMove()).
   */
  void SetDiscMenuWithoutPicture(std::shared_ptr<CDVDOverlay> group);
  void ShowVideo(bool enable);
  /*!
   * \brief Hades: how far to set the player's clock back so that the pictures come due with the
   *        refreshes of the output (ClockAlign.h). Called by the player just before the clock runs
   * \param clock what the clock is to be
   * \param pts the time of a picture; none: of one that the renderer holds
   * \param again the clock starts again (a start, a seek), and its offset from the refreshes with
   *        it; else it goes on (a pause), with the offset it had
   * \return none where it is left as it is: the rates do not fit, or no refresh is known
   */
  std::optional<double> AlignClock(double clock, std::optional<double> pts, bool again);

  /*!
   * \brief True if any subtitle/overlay is visible on the current presented
   *  frame. Per-frame accurate. See OVERLAY::CRenderer::HasVisibleOverlay
   *  for the libass vs PGS/DVB/SPU details.
   *
   *  Must be called after CRenderManager::FrameMove has run this frame
   *  (which calls PrepareOverlays). Reads cached state; cheap.
   */
  bool HasVisibleOverlay() const { return m_overlays.HasVisibleOverlay(m_presentsource); }

  /**
   * If player uses buffering it has to wait for a buffer before it calls
   * AddVideoPicture and AddOverlay. It waits for max 50 ms before it returns -1
   * in case no buffer is available. Player may call this in a loop and decides
   * by itself when it wants to drop a frame.
   */
  int WaitForBuffer(volatile std::atomic_bool& bStop,
                    std::chrono::milliseconds timeout = std::chrono::milliseconds(100));

  /**
   * Can be called by player for lateness detection. This is done best by
   * looking at the end of the queue.
   */
  bool GetStats(int &lateframes, double &pts, int &queued, int &discard);

  /**
   * Video player call this on flush in order to discard any queued frames
   */
  void DiscardBuffer();

  void SetDelay(int delay) { m_videoDelay = delay; }
  int GetDelay() { return m_videoDelay; }

  /*!
   * \brief How far ahead of the clock the picture on screen is, in DVD clock units.
   */
  double GetDisplayLatency() const { return m_displayLatency; }

  void SetVideoSettings(const CVideoSettings& settings);

protected:

  //! Hades: draw the composition of SetDiscMenuWithoutPicture() (GUI pass, no video configured)
  void RenderWithoutPicture();
  //! Hades: SetDiscMenuWithoutPicture() holds a composition
  std::atomic<bool> m_menuWithoutPicture{false};
  //! Hades: ... and it changed since the GUI was last marked dirty for it: marked by FrameMove(),
  //! on the thread of the interface (the window manager's dirty regions are that thread's alone)
  std::atomic<bool> m_menuWithoutPictureChanged{false};
  //! Hades: when (steady milliseconds) the thread that presents began its last pass (FrameMove()),
  //! and the last pass of it that took PRESENTER_HELD_MS or more and when it ended:
  //! PresenterFacts()
  std::atomic<int64_t> m_passBeganMs{-1};
  std::atomic<int64_t> m_longPassMs{-1};
  std::atomic<int64_t> m_longPassEndedMs{-1};

  void PresentSingle(bool clear, DWORD flags, DWORD alpha);
  void PresentFields(bool clear, DWORD flags, DWORD alpha);
  void PresentBlend(bool clear, DWORD flags, DWORD alpha);

  void PrepareNextRender();
  bool IsPresenting();
  bool IsGuiLayer();

  bool Configure();
  void CreateRenderer();
  void DeleteRenderer();

  //! Video-only tap: serve VIDEO capture requests from the just-presented frame.
  void ServiceVideoCaptures();
  //! Hades: the frame of the video alone at its own size (CaptureSpec::videoOwnSize,
  //! VideoFrameCapture.h) from the picture just presented, into result: its pixels, or why none
  void ServiceVideoFrame(KODI::RENDERING::CAPTURE::CaptureResult& result);

  //! Hades: the depth of the subtitles and of the interface over a 3D video for the frame about
  //! to be drawn (CStereoDepthMeter), once a frame
  void StereoDepthFrame();

  void UpdateLatencyTweak();
  //! Hades: what the lip sync with the sound on another output adds to the display latency, in
  //! ms (KODI::UTILS::ChooseLipSync()), with the display latency of advancedsettings.xml
  int LipSyncMs(float manualMs);
  void CheckEnableClockSync();
  //! Hades: whether the refresh rate is a whole multiple of the frame rate, or the other way round
  bool ClockSyncFits();

  CBaseRenderer *m_pRenderer = nullptr;
  //! Owns the video tap's private FBO; render-thread only, reset in UnInit
  std::unique_ptr<KODI::RENDERING::CAPTURE::CCaptureBlit> m_captureBlit;
  //! Hades: the depth measured from a 3D video's two pictures; render thread only, its graphics
  //! freed in UnInit
  KODI::STEREODEPTH::CStereoDepthMeter m_stereoDepth;
  OVERLAY::CRenderer m_overlays;
  CDebugRenderer m_debugRenderer;
  mutable CCriticalSection m_statelock;
  CCriticalSection m_presentlock;
  CCriticalSection m_datalock;
  //! Hades: the requests for a choice of the display mode (TriggerUpdateResolution(), Configure()),
  //! counted on any thread, and the count that the last choice was made for (UpdateResolution(), on
  //! the interface's thread): a request that comes while a choice is made is not lost
  std::atomic<unsigned int> m_resolutionAsked{0};
  unsigned int m_resolutionChosen{0};
  std::atomic_bool m_nativeDVRate{false};
  //! Hades: m_nativeDVRate as the stream of the current file said it (0 or 1), or -1 while it
  //! has not: one value, read once, for the choice that must not be made with the intent of
  //! the file before
  std::atomic_int m_nativeDVIntent{-1};
  //! the stream may get a half refresh rate (see CResolutionUtils::ChooseBestResolution())
  std::atomic_bool m_progressive{false};
  //! m_progressive was set for the current file
  std::atomic_bool m_progressiveSet{false};
  //! a display mode was chosen for the current file
  std::atomic_bool m_fileModeChosen{false};
  //! Within a file the verdict only goes from progressive to not progressive, never back: a stream
  //! reopened in the middle of the file (whose extradata arrived late, or whose decoder forgot a
  //! picture marked interlaced) must not switch the display mode again. Returns whether it changed.
  bool UpdateProgressive(bool progressive);
  //! Hades: see SetWholeMultipleVideo()
  std::atomic<KODI::WINDOWING::WholeMultipleVideo> m_wholeVideo{
      KODI::WINDOWING::WholeMultipleVideo::UNKNOWN};
  //! ... and what a picture says (Dolby Vision, HDR10+ or HLG found in it). Returns whether the
  //! mode is to be chosen again: the setting is on, and the video no longer takes the multiples.
  bool UpdateWholeMultipleVideo(const VideoPicture& picture);
  bool m_bRenderGUI = true;
  bool m_renderedDebugOverlay = false;
  //! Hades: the video of the last GUI pass was drawn in it because its GUI was not composited
  //! (KODI::RENDERING::VideoInGuiPass()): what the log said last
  bool m_guiPassFallback = false;
  bool m_renderDebug = false;
  bool m_renderDebugVideo = false;
  XbmcThreads::EndTime<> m_debugTimer;
  std::atomic_bool m_showVideo = {false};

  enum EPRESENTSTEP
  {
    PRESENT_IDLE     = 0
  , PRESENT_FLIP
  , PRESENT_FRAME
  , PRESENT_FRAME2
  , PRESENT_READY
  };

  enum EPRESENTMETHOD
  {
    PRESENT_METHOD_SINGLE = 0,
    PRESENT_METHOD_BLEND,
    PRESENT_METHOD_BOB,
  };

  enum ERENDERSTATE
  {
    STATE_UNCONFIGURED = 0,
    STATE_CONFIGURING,
    STATE_CONFIGURED,
  };
  ERENDERSTATE m_renderState = STATE_UNCONFIGURED;
  CEvent m_stateEvent;

  /// Display latency tweak value from AdvancedSettings for the current refresh rate
  /// in milliseconds
  //! (Hades: atomic: the player's thread reads it, AlignClock())
  std::atomic<double> m_latencyTweak = 0.0;
  /// Display latency updated in PrepareNextRender in DVD clock units, includes m_latencyTweak
  std::atomic<double> m_displayLatency = 0.0;
  std::atomic_int m_videoDelay = {};
  //! Hades: the lip sync with the sound on another output (LipSyncMs()): whether it was on, and
  //! what the sound outputs and the display were when it was chosen, to choose again when they
  //! change during a video; what the log was told of it
  std::mutex m_lipSyncLock;
  std::atomic<bool> m_lipSyncOn{false};
  std::atomic<uint64_t> m_lipSyncSound{0};
  std::atomic<uint64_t> m_lipSyncDisplay{0};
  std::string m_lipSyncTold;

  int m_QueueSize = 2;
  bool m_ignoresPastPicture = false;
  //! Written by the render thread, read by the video thread for player information.
  std::atomic<int> m_QueueSkip{0};
  //! Hades: the pictures left out before the first one of the video was shown (StartSkips.h): the
  //! clock runs from the first picture ready, and the output may show its first frame some
  //! refreshes later (a change of mode, the renderer set up for it); not counted in m_QueueSkip
  KODI::RENDERQUEUE::CStartSkips m_startSkips;
  //! Hades: the pictures skipped while the video plays, each told in kodi.log with what came before
  //! it (StartSkips.h: CSkipsTold)
  KODI::RENDERQUEUE::CSkipsTold m_skipsTold;
  //! Hades: queued pictures were discarded (a seek, a decoder reset) since the last pass of
  //! FrameMove(), which takes what was measured of the display latency (CMeasuredLatency)
  std::atomic<bool> m_latencyDiscarded{false};

  struct SPresent
  {
    double         pts;
    EFIELDSYNC     presentfield;
    EPRESENTMETHOD presentmethod;
    uint64_t serial; //!< Hades: the number it was added with (CSeekTrace)
    //! Hades: the payloads of the picture for Player.Process(video.sidedata); null unless read
    std::shared_ptr<const KODI::UTILS::SIDEDATA::Snapshot> sideData;
    //! Hades: what the picture is zoomed to (ActiveAreaZoom.h)
    ACTIVEAREA::Decision zoom;
    //! Hades: the rows of the picture and of the bar under its active area (level 5), for
    //! subtitles in the black bars (SubtitleBars.h); 0 where it has none
    int l5Height = 0;
    int l5Bottom = 0;
    int l5Top = 0; //!< (Hades: the rows above it)
    //! Hades: the overlays the picture may show and what they were picked with
    //! (OverlaySelection.h); none for a slot that is free
    KODI::VIDEOPLAYER::OverlayPick overlays;
  } m_Queue[NUM_BUFFERS]{};
  //! Hades: SetOverlayContainer(), SetSubtitlesShown() and SetSubtitleDelay()
  std::atomic<CDVDOverlayContainer*> m_overlayContainer{nullptr};
  mutable CCriticalSection m_subtitleChoiceLock;
  KODI::VIDEOPLAYER::SubtitleChoice m_subtitleChoice;
  //! Hades: while the clock stands (a pause), the pictures held for the screen whose overlays
  //! changed since they picked them pick again (OverlaySelection.h), on the thread of the
  //! interface, before the overlays are prepared (FrameMove())
  void RefreshOverlaysInPause();
  //! Hades: the slots of the picture on screen and of those queued after it (m_presentlock)
  std::vector<int> HeldPictures() const;
  //! Hades: the zoom to the active area of the pictures as they are added (m_presentlock), and what
  //! a picture is zoomed to (AddVideoPicture())
  ACTIVEAREA::CAreaHysteresis m_activeArea;
  //! One reading for zoom, subtitles, projector lens memory and the video analyzer.
  void ReadActiveArea(const VideoPicture& picture, SPresent& slot);
  //! Hades: the bar of the picture presented to the subtitles (render thread)
  void SubtitleBarsToOverlays();
  //! Hades: the frames added so far, and the seeks whose first frame is to come (m_presentlock)
  uint64_t m_addSerial = 0;
  //! Hades: last serial before a queue reset. Written under m_presentlock, read on the render
  //! thread only while the analyzer is open. The old picture may stay visible through a seek.
  std::atomic<uint64_t> m_discardedThrough{0};
  CSeekTrace m_seekTrace;
  //! ... the frame in the slot idx is chosen for the screen: the first after a seek ends it
  void SeekFrameChosen(int idx);
  //! Hades: ... and Player.Process(video.sidedata) is given its payloads, only while it is read: a
  //! relaxed load and the clock otherwise, a pointer swap under a lock of its own otherwise
  void SideDataChosen(int idx);
  //! ... the playback of a file ends: a seek still waiting for its first frame is told
  void SeekTraceEnded();

  std::deque<int> m_free;
  std::deque<int> m_queued;
  std::deque<int> m_discard;

  std::unique_ptr<VideoPicture> m_pConfigPicture;

  VideoPicture m_picture{};

  //! (Hades: atomic: the player's threads write it, the interface's and the renderer's read it)
  std::atomic<float> m_fps{0.0f};
  unsigned int m_orientation = 0;
  int m_NumberBuffers = 0;
  int m_lookAhead = 0; //!< Hades: Configure()
  int m_lateframes = -1;
  double m_presentpts = 0.0;
  EPRESENTSTEP m_presentstep = PRESENT_IDLE;
  XbmcThreads::EndTime<> m_presentTimer;
  bool m_forceNext = false;
  int m_presentsource = 0;
  int m_presentsourcePast = -1;
  XbmcThreads::ConditionVariable m_presentevent;
  CEvent m_flushEvent;
  CEvent m_initEvent;
  CDVDClock &m_dvdClock;
  IRenderMsg *m_playerPort;

  struct CClockSync
  {
    void Reset();
    //! Hades: the offset of the frames from the refreshes, from its samples on one branch
    KODI::RENDERQUEUE::CVsyncPhase m_phase;
    double m_syncOffset;
    bool m_enabled;
  };
  CClockSync m_clockSync;
};
