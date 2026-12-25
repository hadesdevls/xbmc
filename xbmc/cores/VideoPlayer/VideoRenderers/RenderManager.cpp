/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RenderManager.h"

#include "ClockAlign.h"

/* to use the same as player */
#include "../VideoPlayer/DVDClock.h"
#include "FileModeChoice.h"
#include "RenderFactory.h"
#include "RenderFlags.h"
#include "RenderQueueOrder.h"
#include "SceneAhead.h"
#include "ServiceBroker.h"
#include "StereoPictureDepth.h"
#include "VideoInGuiPass.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "messaging/ApplicationMessenger.h"
#include "network/ProjectorFeed.h"
#include "rendering/capture/CaptureBlit.h"
#include "rendering/capture/CaptureMetadata.h"
#include "rendering/capture/CaptureService.h"
#include "rendering/capture/VideoFrameCapture.h"
#include "settings/AdvancedSettings.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/SingleLock.h"
#include "utils/DisplayIdentity.h"
#include "utils/LipSync.h"
#include "utils/MathUtils.h"
#include "utils/SideData.h"
#include "utils/SoundOutputs.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/VideoModeChange.h"
#include "windowing/WinSystem.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <vector>
#ifdef HAVE_DVBRIDGE
#include "DVBridgeGLES.h"
#include "HadesScopesService.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "dvbridge_l5area.h"
#include "windowing/gbm/WinSystemGbmGLESContext.h"
#endif

using namespace std::chrono_literals;

namespace
{
/*!
 * \brief Hades: the view of the subtitles kept inside the band of a scope picture (network/ProjectorFeed.h,
 *        SafeBand()): the projector zooms or stretches the 16:9 frame beyond a scope screen above and below it, and
 *        what is drawn there is not seen. Of a fullscreen video in 2D only (each eye of a 3D video has its own place
 *        and depth); the view is left as it is elsewhere. True where it was narrowed.
 */
bool SubtitleBand(CRect& view)
{
  const double band = PROJECTOR::SafeBand();
  if (!(band > 0.0) || view.Height() <= 0.0f)
    return false;
  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  const RenderStereoMode stereo = gfx.GetStereoMode();
  if (!gfx.IsFullScreenVideo() ||
      (stereo != RenderStereoMode::OFF && stereo != RenderStereoMode::MONO))
    return false;
  // (the shape of the view as the display shows it: its pixels may not be square)
  const double height = static_cast<double>(view.Height());
  const double frame = static_cast<double>(view.Width()) *
                       static_cast<double>(gfx.GetResInfo().fPixelRatio) / height;
  const float inset = static_cast<float>(PROJECTOR::InsetOf(band, frame) * height);
  if (inset < 1.0f)
    return false;
  view.y1 += inset;
  view.y2 -= inset;
  return true;
}

/*!
 * \brief Hades (3.0): the view of the subtitles in the shape of the user's screen (windowing/ScreenShape.h), also where the
 *        picture is not placed in it: native Dolby Vision, which goes out as it is. True where there is a shape.
 */
bool SubtitleShape(CRect& view)
{
  const CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  if (!gfx.IsFullScreenVideo() || gfx.IsCalibrating() || !gfx.GetScreenShape().Any())
    return false;
  view = gfx.GetViewWindow();
  return true;
}
} // namespace

void CRenderManager::CClockSync::Reset()
{
  m_phase.Reset();
  m_syncOffset = 0;
  m_enabled = false;
}

CRenderManager::CRenderManager(CDVDClock &clock, IRenderMsg *player) :
  m_dvdClock(clock),
  m_playerPort(player)
{
}

CRenderManager::~CRenderManager()
{
  delete m_pRenderer;
}

void CRenderManager::GetVideoRect(CRect& source, CRect& dest, CRect& view) const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    m_pRenderer->GetVideoRect(source, dest, view);
}

float CRenderManager::GetAspectRatio() const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    return m_pRenderer->GetAspectRatio();
  else
    return 1.0f;
}

unsigned int CRenderManager::GetOrientation() const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    return m_pRenderer->GetOrientation();
  else
    return 0;
}

void CRenderManager::SetVideoSettings(const CVideoSettings& settings)
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
  {
    m_pRenderer->SetVideoSettings(settings);
  }
}

bool CRenderManager::Configure(const VideoPicture& picture,
                               float fps,
                               unsigned int orientation,
                               int buffers,
                               bool progressive,
                               int lookAhead)
{

  // check if something has changed
  {
    std::unique_lock lock(m_statelock);

    if (!m_bRenderGUI)
      return true;

    // (Hades: m_picture keeps the mastering display that the renderer was set up with: where the
    // output does not take another one live, the next picture asks for the renderer again. So does
    // one like m_picture where the output took another one before, and did not take this one back)
    if (m_pRenderer != nullptr &&
        m_picture.IsSameParams(picture, m_pRenderer->SupportsLiveHDRMetadata()) &&
        m_orientation == orientation && m_NumberBuffers == buffers && m_lookAhead == lookAhead &&
        !m_pRenderer->ConfigChanged(picture) &&
        !CServiceBroker::GetWinSystem()->TakeHDRMetadataKept())
    {
      const bool fpsChanged = m_fps != fps;
      if (fpsChanged)
      {
        CLog::Log(LOGDEBUG, "CRenderManager::Configure - framerate changed from {:4.2f} to {:4.2f}",
                  m_fps.load(), fps);
        // Serialize the rate change and timing reset with picture selection and queue resets.
        std::unique_lock lock2(m_presentlock);
        m_fps = fps;
        m_pRenderer->SetFps(fps);
        // Clear stale vsync/late-frame state from the old framerate; CheckEnableClockSync() will recalibrate on the next FrameMove on the main thread.
        m_clockSync.Reset();
        m_dvdClock.SetVsyncAdjust(0);
        m_lateframes = -1;
      }
      // the trigger last, once everything the new choice reads is set (Hades: also for the first
      // picture of a file opened over another whose stream goes out natively: ModeChosenAgain())
      // (Hades: and when a picture shows that the video no longer takes the whole-number
      // multiples of its frame rate, WholeMultiple.h: never with the setting off)
      const bool progressiveChanged = UpdateProgressive(progressive);
      const bool wholeChanged = UpdateWholeMultipleVideo(picture);
      if (VIDEOPLAYER::ModeChosenAgain(fpsChanged, progressiveChanged || wholeChanged,
                                       m_fileModeChosen, m_nativeDVIntent))
        ++m_resolutionAsked;
      return true;
    }
  }

  CLog::Log(LOGDEBUG,
            "CRenderManager::Configure - change configuration. {}x{}. display: {}x{}. framerate: "
            "{:4.2f}.",
            picture.iWidth, picture.iHeight, picture.iDisplayWidth, picture.iDisplayHeight, fps);

  // make sure any queued frame was fully presented
  {
    std::unique_lock lock(m_presentlock);
    XbmcThreads::EndTime<> endtime(5000ms);
    m_forceNext = true;
    while (m_presentstep != PRESENT_IDLE)
    {
      if(endtime.IsTimePast())
      {
        CLog::Log(LOGWARNING, "CRenderManager::Configure - timeout waiting for state");
        m_forceNext = false;
        return false;
      }
      m_presentevent.wait(lock, endtime.GetTimeLeft());
    }
    m_forceNext = false;
  }

  {
    std::unique_lock lock(m_statelock);
    m_picture.SetParams(picture);
#ifdef HAVE_DVBRIDGE
    // A native stream keeps its display mode for the whole stream: pictures that lose their Dolby
    // Vision metadata (the ordinary output, until it comes back) must not switch the mode during
    // playback. VideoPlayer sets it when the stream opens, UnInit() and NewFile() clear it; a
    // picture with metadata only adds to it.
    if (DVBRIDGE::WantsNativeOutputMode(&picture))
    {
      m_nativeDVRate = true;
      // (raised only from what the stream said: a late picture of the file before does not
      // make the intent of a new file known)
      int no = 0;
      m_nativeDVIntent.compare_exchange_strong(no, 1);
    }
#endif
    m_fps = fps;
    UpdateProgressive(progressive);
    // (the mode is chosen again once this configuration is done: Configure())
    UpdateWholeMultipleVideo(picture);
    m_orientation = orientation;
    m_NumberBuffers  = buffers;
    m_lookAhead = lookAhead;
    m_renderState = STATE_CONFIGURING;
    m_stateEvent.Reset();
    m_pConfigPicture = std::make_unique<VideoPicture>();
    m_pConfigPicture->CopyRef(picture);

    std::unique_lock lock2(m_presentlock);
    m_clockSync.Reset();
    m_dvdClock.SetVsyncAdjust(0);
    m_presentstep = PRESENT_READY;
    m_presentevent.notifyAll();
  }

  if (!m_stateEvent.Wait(1000ms))
    CLog::Log(LOGWARNING, "CRenderManager::Configure - timeout waiting for configure");

  // a configure still in progress holds m_statelock, wait for it and use its result
  std::unique_lock lock(m_statelock);
  if (m_renderState != STATE_CONFIGURED)
  {
    CLog::Log(LOGWARNING, "CRenderManager::Configure - failed to configure");
    return false;
  }

  return true;
}

bool CRenderManager::Configure()
{
  // lock all interfaces
  std::unique_lock lock(m_statelock);
  std::unique_lock lock2(m_presentlock);
  std::unique_lock lock3(m_datalock);

  if (m_pRenderer)
  {
    m_pRenderer->PrepareForReconfigure();
    DeleteRenderer();
  }

  if (!m_pRenderer)
  {
    CreateRenderer();
    if (!m_pRenderer)
      return false;
  }

  m_pRenderer->SetVideoSettings(m_playerPort->GetVideoSettings());
  m_pRenderer->SetContainerCrop(m_pConfigPicture->crop); // (Hades: ContainerCrop.h)
  bool result = m_pRenderer->Configure(*m_pConfigPicture, m_fps, m_orientation);
#ifdef HAVE_DVBRIDGE
  // Hades: the output of the video is set up, or could not be: a change of mode that waited for
  // it goes out with the next commit (CModeChangeHold)
  if (auto* dvWindow = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
          CServiceBroker::GetWinSystem()))
    dvWindow->VideoOutputConfigured();
#endif
  if (result)
  {
    CRenderInfo info = m_pRenderer->GetRenderInfo();
    m_ignoresPastPicture = info.ignoresPastPicture;
    int renderbuffers = info.max_buffer_size;
    // (Hades: with the pictures that the decoder keeps for HDR10 measured further ahead, where the
    // video is mapped by its scene; as Kodi sizes it otherwise, SceneAhead.h)
    m_QueueSize = KODI::RENDERQUEUE::SCENEAHEAD::Queue(m_NumberBuffers, renderbuffers, m_lookAhead,
                                                       info.scene_mapped);
    if (m_NumberBuffers > 0 && m_QueueSize > std::min(m_NumberBuffers, renderbuffers))
      CLog::Log(LOGINFO,
                "CRenderManager::Configure - HDR10 mapped by its scene, measured further ahead: a "
                "queue of {} pictures ({} for the decoder, {} more that it keeps for them)",
                m_QueueSize, m_NumberBuffers, m_QueueSize - m_NumberBuffers);

    if(m_QueueSize < 2)
    {
      m_QueueSize = 2;
      CLog::Log(LOGWARNING, "CRenderManager::Configure - queue size too small ({}, {}, {})",
                m_QueueSize, renderbuffers, m_NumberBuffers);
    }

    m_pRenderer->SetBufferSize(m_QueueSize);
    m_pRenderer->Update();
    // Hades: before the first picture, where nothing waits for it (HadesScopesService.h)
    if (!m_startSkips.FirstShown())
      HADES_SCOPES::Prepare();

    m_playerPort->UpdateRenderInfo(info);
    m_playerPort->UpdateGuiRender(true);
    m_playerPort->UpdateVideoRender(m_pRenderer->VideoBypassesFramebuffer());

    m_discardedThrough.store(m_addSerial, std::memory_order_relaxed);
    m_queued.clear();
    m_discard.clear();
    m_free.clear();
    m_presentsource = 0;
    m_presentsourcePast = -1;
    for (int i=1; i < m_QueueSize; i++)
      m_free.push_back(i);
    // Hades: the stream set up again while the video plays (a picture of it was shown): the
    // pictures that come due before its first frame are counted apart, as at the start
    // (StartSkips.h)
    if (m_startSkips.FirstShown())
      m_startSkips.Start(true);

    m_bRenderGUI = true;
    ++m_resolutionAsked;
    m_presentstep = PRESENT_IDLE;
    m_presentpts = DVD_NOPTS_VALUE;
    m_lateframes = -1;
    // Hades: a stream starts: its first picture is zoomed to its own area (ActiveAreaZoom.h)
    m_activeArea.Reset();
    // Hades: ... and the shape of its pictures is of another video for a projector
    // (network/ProjectorFeed.h)
    PROJECTOR::FeedNewVideo();
    m_presentevent.notifyAll();
    m_renderedDebugOverlay = false;
    m_renderDebug = false;
    m_clockSync.Reset();
    m_dvdClock.SetVsyncAdjust(0);
#ifdef HAVE_DVBRIDGE
    // Hades: a stream starts: what the window system measured of the display latency before is
    // taken from its first frame on (CMeasuredLatency)
    if (auto* dvWindow = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
            CServiceBroker::GetWinSystem()))
      dvWindow->VideoLatencyCommit(true);
#endif
    m_overlays.Reset();
    for (SPresent& present : m_Queue)
      present.overlays = {}; // (Hades: OverlaySelection.h)
    OVERLAY::MarkDirty();
    m_overlays.SetStereoMode(m_picture.stereoMode);

    m_renderState = STATE_CONFIGURED;

    CLog::Log(LOGDEBUG, "CRenderManager::Configure - {}", m_QueueSize);
  }
  else
    m_renderState = STATE_UNCONFIGURED;

  m_pConfigPicture.reset();

  m_stateEvent.Set();
  m_playerPort->VideoParamsChange();
  return result;
}

namespace
{
int64_t SteadyMs()
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
} // namespace

void CRenderManager::PresenterFacts(KODI::VIDEOPLAYER::BufferWaitFacts& f)
{
  const int64_t now = SteadyMs();
  // (the player's changes of mode, at the opening of its video and during playback, each under a
  // KODI::WINDOWING::CVideoModeChange::CScope)
  f.modeChangeForMs = KODI::WINDOWING::CVideoModeChange::UnderWayMs();
  f.sinceModeChangeMs = KODI::WINDOWING::CVideoModeChange::SinceEndedMs();
  const int64_t pass = m_passBeganMs;
  f.sincePassMs = pass >= 0 ? now - pass : -1;
  const int64_t longEnded = m_longPassEndedMs;
  f.longPassMs = longEnded >= 0 && now - longEnded <= f.waitedMs ? m_longPassMs.load() : -1;
  {
    // (a configure in progress holds m_statelock for as long as it takes: not waited for)
    std::unique_lock lock(m_statelock, std::try_to_lock);
    f.configured = lock.owns_lock() && m_renderState == STATE_CONFIGURED;
  }
  std::unique_lock lock(m_presentlock);
  f.queued = static_cast<int>(m_queued.size());
  f.discard = static_cast<int>(m_discard.size());
  if (!m_queued.empty() && m_dvdClock.GetClockSpeed() > 0)
    f.nextInMs = DVD_TIME_TO_MSEC(m_Queue[m_queued.front()].pts - m_dvdClock.GetClock());
}

bool CRenderManager::IsConfigured() const
{
  std::unique_lock lock(m_statelock);
  if (m_renderState == STATE_CONFIGURED)
    return true;
  else
    return false;
}

void CRenderManager::ShowVideo(bool enable)
{
  m_showVideo = enable;
  if (!enable)
    DiscardBuffer();
}

void CRenderManager::FrameWait(std::chrono::milliseconds duration)
{
  XbmcThreads::EndTime<> timeout{duration};
  std::unique_lock lock(m_presentlock);
  while(m_presentstep == PRESENT_IDLE && !timeout.IsTimePast())
    m_presentevent.wait(lock, timeout.GetTimeLeft());
}

bool CRenderManager::IsPresenting()
{
  if (!IsConfigured())
    return false;

  std::unique_lock lock(m_presentlock);
  if (!m_presentTimer.IsTimePast())
    return true;
  else
    return false;
}

void CRenderManager::FrameMove()
{
  // Hades: a disc's menu composition shown with no picture changed (SetDiscMenuWithoutPicture(),
  // on the thread of the player): the GUI is marked dirty here, on the thread of the interface,
  // also while no video is configured; after the windows were processed, so that the GUI pass of
  // this frame draws it (CGUIWindowManager::MarkedSinceProcess())
  if (m_menuWithoutPictureChanged.exchange(false))
    OVERLAY::MarkDirty();

  // Hades: when this pass of the thread that presents began, and the one before it if it took long
  // (PresenterFacts())
  {
    const int64_t now = SteadyMs();
    const int64_t before = m_passBeganMs.exchange(now);
    if (before >= 0 && now - before >= KODI::VIDEOPLAYER::PRESENTER_HELD_MS)
    {
      m_longPassMs = now - before;
      m_longPassEndedMs = now;
    }
  }
  bool firstFrame = false;
  UpdateResolution();

  {
    std::unique_lock lock(m_statelock);

    if (m_renderState == STATE_UNCONFIGURED)
      return;
    else if (m_renderState == STATE_CONFIGURING)
    {
      lock.unlock();
      if (!Configure())
        return;
      UpdateLatencyTweak();
      firstFrame = true;
      FrameWait(50ms);
      // The video thread can change the rate or request another configuration while we wait.
      lock.lock();
      if (m_renderState != STATE_CONFIGURED)
        return;
    }

    CheckEnableClockSync();

    // Hades: the sound outputs or the display changed during the video: the lip sync with the
    // sound on another output is chosen again (LipSyncMs()); never while it is off
    if (m_lipSyncOn && (KODI::UTILS::CSoundOutputsInUse::Generation() != m_lipSyncSound ||
                        KODI::UTILS::CDrivenDisplayLatency::Generation() != m_lipSyncDisplay))
      UpdateLatencyTweak();
  }
#ifdef HAVE_DVBRIDGE
  // Hades: a seek (or a decoder reset) since the last pass: what was measured of the display latency
  // until it is taken from here on, before a picture after it is chosen (DiscardBuffer())
  if (m_latencyDiscarded.exchange(false))
  {
    if (auto* dvWindow = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
            CServiceBroker::GetWinSystem()))
      dvWindow->VideoLatencyCommit(false);
  }
#endif
  {
    std::unique_lock lock2(m_presentlock);

    if (m_queued.empty())
    {
      m_presentstep = PRESENT_IDLE;
    }
    else
    {
      m_presentTimer.Set(1000ms);
    }

    if (m_presentstep == PRESENT_READY)
      PrepareNextRender();

    if (m_presentstep == PRESENT_FLIP)
    {
      m_presentstep = PRESENT_FRAME;
      m_presentevent.notifyAll();
    }

    // release all previous
    for (std::deque<int>::iterator it = m_discard.begin(); it != m_discard.end(); )
    {
      // renderer may want to keep the frame for postprocessing
      if (!m_pRenderer->NeedBuffer(*it) || !m_bRenderGUI)
      {
        m_pRenderer->ReleaseBuffer(*it);
        m_overlays.Release(*it);
        m_Queue[*it].overlays = {}; // (Hades: OverlaySelection.h)
        m_free.push_back(*it);
        it = m_discard.erase(it);
      }
      else
        ++it;
    }

    m_playerPort->UpdateRenderBuffers(m_queued.size(), m_discard.size(), m_free.size());
    m_bRenderGUI = true;
  }

  m_playerPort->UpdateGuiRender(IsGuiLayer() || !m_pRenderer->VideoBypassesFramebuffer() ||
                                firstFrame);

  // Hades: subtitles turned off or on, moved in time or another track chosen while the clock
  // stands: the picture on screen and those queued after it show it now (OverlaySelection.h)
  RefreshOverlaysInPause();

  // Run libass for the current PTS and cache the output for ConvertLibass
  // to use during the render pass. PrepareOverlays MarkDirty's on libass
  // changes and on PGS/DVB/SPU arrival/disappearance.
  m_overlays.PrepareOverlays(m_presentsource);

  StereoDepthFrame();
}

bool CRenderManager::StereoVideo() const
{
  std::unique_lock lock(m_statelock);
  return !m_picture.stereoMode.empty() && m_picture.stereoMode != "mono";
}

void CRenderManager::StereoDepthFrame()
{
  using namespace KODI::STEREODEPTH;

  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  if (!m_pRenderer)
  {
    gfx.SetGuiDepthOverVideo(0.0f);
    m_overlays.SetPictureDepth(0.0f); // (Hades: a disc's menu without a picture is in the plane of the screen)
    return;
  }

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  CStereoDepthMeter::Facts facts;
  facts.automatic = settings->GetInt(CSettings::SETTING_SUBTITLES_HADESSTEREODEPTH) ==
                    CSettings::HADES_STEREO_DEPTH_AUTOMATIC;
  facts.fixedPixels = settings->GetInt(CSettings::SETTING_SUBTITLES_STEREOSCOPICDEPTH);
  facts.mode = gfx.GetStereoMode();
  facts.stereoVideo = StereoVideo(); // (Hades: under m_statelock)
  // Hades: the depth of the whole picture, before its place is asked below
  facts.pictureDepth =
      facts.stereoVideo ? PictureDepth(settings->GetInt(CSettings::SETTING_VIDEOPLAYER_HADES3DDEPTH))
                        : 0.0f;
  m_pRenderer->SetPictureDepth(facts.pictureDepth);
  m_overlays.SetPictureDepth(facts.pictureDepth);
  // the video of a renderer that composites the interface over it (HDR) is drawn after the
  // interface's passes (RenderEx(), for each eye: CApplication::Render()), under the interface
  facts.drawnInGuiPass = m_pRenderer->IsGuiLayer();
  // Hades: ... in the view of each eye, where the window system draws it so (not under native Dolby Vision): each
  // eye of it is copied there, after it is drawn and before the subtitles drawn with it (AfterVideo() in Render())
  facts.drawnInEachEye = !facts.drawnInGuiPass &&
                         CServiceBroker::GetWinSystem()->IsGuiComposite() &&
                         CServiceBroker::GetWinSystem()->VideoLayerInEachEye();
  facts.fullscreen = gfx.IsFullScreenVideo();
  facts.discDepth = m_playerPort->SubtitleDepthFromDisc();
  facts.discOffset = m_playerPort->GetSubtitlePlaneOffset(m_Queue[m_presentsource].pts);
  CRect src;
  CRect dst;
  CRect view;
  m_pRenderer->GetVideoRect(src, dst, view);
  facts.sourceWidth = src.Width();
  facts.destWidth = dst.Width();
  const OVERLAY::CRenderer::SubtitleEvent subtitles = m_overlays.GetSubtitleEvent();
  facts.subtitleVisible = subtitles.visible;
  facts.subtitleEvent = subtitles.event;
  facts.subtitleArea = subtitles.area;
  facts.guiShown = gfx.GuiOverVideo();

  const CStereoDepthMeter::Depths depths = m_stereoDepth.Frame(facts);
  m_overlays.SetMeasuredSubtitleDepth(depths.subtitles);
  gfx.SetGuiDepthOverVideo(depths.guiPixels);
}

void CRenderManager::PreInit()
{
  {
    std::unique_lock lock(m_statelock);
    if (m_renderState != STATE_UNCONFIGURED)
      return;
  }

  if (!CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    m_initEvent.Reset();
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RENDERER_PREINIT);
    if (!m_initEvent.Wait(2000ms))
    {
      CLog::Log(LOGERROR, "{} - timed out waiting for renderer to preinit", __FUNCTION__);
    }
  }

  std::unique_lock lock(m_statelock);

  if (!m_pRenderer)
  {
    CreateRenderer();
  }

  UpdateLatencyTweak();

  m_QueueSize   = 2;
  m_QueueSkip   = 0;
  m_startSkips.Start();
  m_skipsTold.Start();
  m_presentstep = PRESENT_IDLE;
  m_bRenderGUI = true;

  m_initEvent.Set();
}

void CRenderManager::SideDataChosen(int idx)
{
  auto& sideData = KODI::UTILS::SIDEDATA::CSideData::Get();
  if (sideData.Wanted())
    sideData.Shown(m_Queue[idx].sideData);
}

void CRenderManager::UnInit()
{
  KODI::UTILS::SIDEDATA::CSideData::Get().Clear();
  if (!CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    m_initEvent.Reset();
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RENDERER_UNINIT);
    if (!m_initEvent.Wait(2000ms))
    {
      CLog::Log(LOGERROR, "{} - timed out waiting for renderer to uninit", __FUNCTION__);
    }
  }

  SeekTraceEnded();

  std::unique_lock lock(m_statelock);

  m_overlays.UnInit();
  m_debugRenderer.Dispose();

#ifdef HAVE_DVBRIDGE
  // (Hades: the video ended: what was raised of the clock of the GPU for it goes back)
  if (auto* const window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
          CServiceBroker::GetWinSystem()))
    window->VideoPicturesEnded();
#endif

  m_captureBlit.reset();
  m_stereoDepth.Release();
  m_overlays.SetMeasuredSubtitleDepth(std::nullopt);
  CServiceBroker::GetWinSystem()->GetGfxContext().SetGuiDepthOverVideo(0.0f);
  DeleteRenderer();

  m_renderState = STATE_UNCONFIGURED;
  m_picture.Reset();
  m_nativeDVIntent = -1;
  m_nativeDVRate = false;
  m_progressive = false;
  m_progressiveSet = false;
  m_fileModeChosen = false;
  m_bRenderGUI = false;

  m_initEvent.Set();
}

bool CRenderManager::Flush(bool wait, bool saveBuffers)
{
  if (!m_pRenderer)
    return true;

  if (CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    CLog::Log(LOGDEBUG, "{} - flushing renderer", __FUNCTION__);

// fix deadlock on Windows only when is enabled 'Sync playback to display'
#ifndef TARGET_WINDOWS
    CSingleExit exitlock(CServiceBroker::GetWinSystem()->GetGfxContext());
#endif

    std::unique_lock lock(m_statelock);
    std::unique_lock lock2(m_presentlock);
    std::unique_lock lock3(m_datalock);

    if (m_pRenderer)
    {
      m_overlays.Flush();
      for (SPresent& present : m_Queue)
        present.overlays = {}; // (Hades: OverlaySelection.h)
      m_debugRenderer.Flush();
      // Hades: what was measured of the depth of a 3D video is of pictures no longer shown
      m_stereoDepth.Flush();
      // Hades: the renderer flushed: the first picture after it is zoomed to its own area
      // (ActiveAreaZoom.h)
      m_activeArea.Reset();

      if (!m_pRenderer->Flush(saveBuffers))
      {
        m_discardedThrough.store(m_addSerial, std::memory_order_relaxed);
        m_queued.clear();
        m_discard.clear();
        m_free.clear();
        m_presentsource = 0;
        m_presentsourcePast = -1;
        m_presentstep = PRESENT_IDLE;
        m_lateframes = -1;
        for (int i = 1; i < m_QueueSize; i++)
          m_free.push_back(i);
      }

      m_flushEvent.Set();
#ifdef HAVE_DVBRIDGE
      // lets the DV statistics tell seek/stream-change gaps from stalls
      if (auto* dvWindow = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
              CServiceBroker::GetWinSystem()))
      {
        dvWindow->DVBridgeFlushed();
        dvWindow->VideoPicturesFlushed();
        // (Hades: ... and a seek takes what was measured of the display latency until it, where
        // the picture changes anyway: CMeasuredLatency)
        dvWindow->VideoLatencyCommit(false);
      }
#endif
    }
  }
  else
  {
    m_flushEvent.Reset();
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RENDERER_FLUSH);
    if (wait)
    {
      if (!m_flushEvent.Wait(1000ms))
      {
        CLog::Log(LOGERROR, "{} - timed out waiting for renderer to flush", __FUNCTION__);
        return false;
      }
      else
        return true;
    }
  }
  return true;
}

void CRenderManager::CreateRenderer()
{
  if (!m_pRenderer)
  {
    CVideoBuffer *buffer = nullptr;
    if (m_pConfigPicture)
      buffer = m_pConfigPicture->videoBuffer;

    auto renderers = VIDEOPLAYER::CRendererFactory::GetRenderers();
    for (auto &id : renderers)
    {
      if (id == "default")
        continue;

      m_pRenderer = VIDEOPLAYER::CRendererFactory::CreateRenderer(id, buffer);
      if (m_pRenderer)
      {
        return;
      }
    }
    m_pRenderer = VIDEOPLAYER::CRendererFactory::CreateRenderer("default", buffer);
  }
}

void CRenderManager::DeleteRenderer()
{
  if (m_pRenderer)
  {
    CLog::Log(LOGDEBUG, "{} - deleting renderer", __FUNCTION__);

    delete m_pRenderer;
    m_pRenderer = NULL;
  }
}

bool CRenderManager::CompositeVideoCapture(KODI::RENDERING::CAPTURE::CaptureResult& result)
{
  std::unique_lock lock(m_statelock);
  if (m_renderState != STATE_CONFIGURED || !m_pRenderer)
    return true;

  return m_pRenderer->CompositeVideoCapture(result);
}

void CRenderManager::ServiceVideoCaptures()
{
  using namespace KODI::RENDERING::CAPTURE;

  const auto captureService = CServiceBroker::GetCaptureService();
  if (!captureService)
    return;

  const auto requests = captureService->TakeActive(CaptureContent::VIDEO);
  if (requests.empty())
    return;

  // Hades: the frame of the video alone at its own size; where none can be made, the request is
  // completed with no pixels and why (TakeActive() gives the one request latched in this frame)
  if (requests.front()->spec.videoOwnSize)
  {
    for (const auto& request : requests)
    {
      CaptureResult result;
      ServiceVideoFrame(result);
      captureService->Complete(request, std::move(result));
    }
    return;
  }

  // the renderer does not draw video into the framebuffer, so the copy-back
  // below would capture the GUI (if any) instead of the video; fail the request
  if (m_pRenderer->VideoBypassesFramebuffer())
  {
    for (const auto& request : requests)
    {
      CaptureResult result;
      if (m_pRenderer->CaptureVideoFrame(request->spec, result))
        captureService->Complete(request, std::move(result));
      else
        captureService->Fail(request);
    }
    return;
  }

  CRect src;
  CRect dst;
  CRect view;
  m_pRenderer->GetVideoRect(src, dst, view);

  // zoom modes push destRect past the output; the copy is clamped to the
  // visible region, so native-size targets must be sized from it too
  const CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  CRect visible{dst};
  visible.Intersect(
      CRect(0.0f, 0.0f, static_cast<float>(gfx.GetWidth()), static_cast<float>(gfx.GetHeight())));

  if (!m_captureBlit)
    m_captureBlit = std::make_unique<CCaptureBlit>();

  for (const auto& request : requests)
  {
    const unsigned int width =
        request->spec.width ? request->spec.width : static_cast<unsigned int>(visible.Width());
    const unsigned int height =
        request->spec.height ? request->spec.height : static_cast<unsigned int>(visible.Height());

    CaptureResult result;
    if (m_captureBlit->Blit(visible, width, height, request->spec.format) &&
        m_captureBlit->Read(result))
    {
      result.color = GetOutputColorMetadata(*CServiceBroker::GetWinSystem());
      // the presented PQ is the content's during passthrough, so carry its
      // mastering metadata verbatim: the source peak an SDR tonemap needs.
      // NOTE: m_picture, not m_pConfigPicture, which Configure() has already
      // reset by the time this frame reaches CONFIGURED.
      {
        // (Hades: under m_statelock, as Configure() writes them on the player's thread)
        std::unique_lock lock(m_statelock);
        result.hasDisplayMetadata = m_picture.hasDisplayMetadata;
        result.displayMetadata = m_picture.displayMetadata;
        result.hasLightMetadata = m_picture.hasLightMetadata;
        result.lightMetadata = m_picture.lightMetadata;
      }
      // Hades: ... unless the window system knows those of the picture on the output, which the
      // capture is of: the video's in passthrough, or those of the picture made for the output
      // from it (adapted to the display, Dolby Vision rebuilt as HDR10 or composed natively)
      FillOutputHdrMetadata(*CServiceBroker::GetWinSystem(), result);
      result.content = CaptureContent::VIDEO; // this tap delivers video-only
      captureService->Complete(request, std::move(result));
    }
    else
      captureService->Fail(request);
  }
}

void CRenderManager::ServiceVideoFrame(KODI::RENDERING::CAPTURE::CaptureResult& result)
{
  using namespace KODI::RENDERING::CAPTURE;
  namespace VF = VIDEOFRAME;

  const auto start = std::chrono::steady_clock::now();
  result.content = CaptureContent::VIDEO;
  CWinSystemBase& winSystem = *CServiceBroker::GetWinSystem();
  const CGraphicContext& gfx = winSystem.GetGfxContext();
  std::string how;
  bool captured = false;

  if (m_pRenderer->VideoBypassesFramebuffer())
  {
    // the video goes to the display on a plane of its own, never into the framebuffer: the renderer
    // draws its decoded picture at its own size, tagged as the video is coded (CaptureVideoFrame())
    CaptureSpec own;
    own.content = CaptureContent::VIDEO;
    own.format = CaptureFormat::NATIVE;
    captured = m_pRenderer->CaptureVideoFrame(own, result);
    if (captured)
    {
      result.videoOwnSize = true;
      how = "the decoded picture, drawn at its own size from the plane that shows it";
    }
    else
      result.videoWhyNot = "the video goes to the display on a plane of its own, and this way of "
                           "showing it gives no picture to read";
  }
  else
  {
    CRect src;
    CRect dst;
    CRect view;
    m_pRenderer->GetVideoRect(src, dst, view);
    // (a picture of its own for what is presented, native Dolby Vision's: read there, never drawn)
    const bool separate = winSystem.HasCaptureFramebuffer();
    VF::Decision d =
        VF::Decide(src.Width(), src.Height(), dst.x1, dst.y1, dst.x2, dst.y2, gfx.GetWidth(),
                   gfx.GetHeight(), !separate && m_pRenderer->CanCaptureVideoOwnSize());
    if (d.way == VF::Way::RENDERER)
    {
      captured = m_pRenderer->CaptureVideoOwnSize(result, how);
      result.videoOwnSize = captured;
      // (the renderer could not: where it is drawn, as for any other way)
      if (!captured)
        d = VF::Decide(src.Width(), src.Height(), dst.x1, dst.y1, dst.x2, dst.y2, gfx.GetWidth(),
                       gfx.GetHeight(), false);
    }
    if (!captured && (d.way == VF::Way::READ || d.way == VF::Way::AS_SHOWN))
    {
      CRect visible{dst};
      visible.Intersect(CRect(0.0f, 0.0f, static_cast<float>(gfx.GetWidth()),
                              static_cast<float>(gfx.GetHeight())));
      if (!m_captureBlit)
        m_captureBlit = std::make_unique<CCaptureBlit>();
      // (at the size of the region read: no scaling)
      captured = m_captureBlit->Blit(visible, d.width, d.height, CaptureFormat::NATIVE) &&
                 m_captureBlit->Read(result);
      if (captured)
      {
        result.videoOwnSize = d.way == VF::Way::READ;
        if (d.way == VF::Way::AS_SHOWN)
          how = StringUtils::Format("read at the size it is shown, not its own ({}x{}): {}",
                                    std::lround(src.Width()), std::lround(src.Height()), d.why);
        else if (separate)
          how = "read at its own size from the picture of the output before it is packed for the "
                "link";
        else
          how = "read at its own size where it is drawn for the display (with the display's 3D "
                "LUT where one is applied)";
      }
      else
        result.videoWhyNot = "the picture could not be read where it is drawn";
    }
    else if (!captured)
      result.videoWhyNot = d.why ? d.why : "no picture is shown";

    if (captured)
    {
      // tagged as the picture drawn for the display is coded, with the HDR metadata of the picture
      // on the output, as a screenshot is (ServiceVideoCaptures())
      result.color = GetOutputColorMetadata(winSystem);
      {
        // (Hades: under m_statelock, as Configure() writes them on the player's thread)
        std::unique_lock lock(m_statelock);
        result.hasDisplayMetadata = m_picture.hasDisplayMetadata;
        result.displayMetadata = m_picture.displayMetadata;
        result.hasLightMetadata = m_picture.hasLightMetadata;
        result.lightMetadata = m_picture.lightMetadata;
      }
      FillOutputHdrMetadata(winSystem, result);
    }
  }

  if (!captured)
  {
    result.pixels.reset();
    return;
  }
  // (of a 3D video, what is presented first: one eye, as the source rectangle of that pass takes it)
  if (StereoVideo()) // (Hades: under m_statelock)
    how += "; of a 3D video, the eye drawn first";
  const auto ms = std::chrono::duration_cast<std::chrono::microseconds>(
                      std::chrono::steady_clock::now() - start)
                      .count() /
                  1000.0;
  result.videoHow = StringUtils::Format("{}; {:.1f} ms on the thread that draws", how, ms);
}

void CRenderManager::SetViewMode(int iViewMode)
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    m_pRenderer->SetViewMode(iViewMode);
  m_playerPort->VideoParamsChange();
}

RESOLUTION CRenderManager::GetResolution()
{
  RESOLUTION res = CServiceBroker::GetWinSystem()->GetGfxContext().GetVideoResolution();

  std::unique_lock lock(m_statelock);
  if (m_renderState == STATE_UNCONFIGURED)
    return res;

  if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE) != ADJUST_REFRESHRATE_OFF)
  {
    res = CResolutionUtils::ChooseBestResolution(m_fps, m_picture.iWidth, m_picture.iHeight,
                                                 !m_picture.stereoMode.empty(), m_nativeDVRate,
                                                 m_progressive, m_wholeVideo);
  }

  return res;
}

void CRenderManager::SetDiscMenuWithoutPicture(std::shared_ptr<CDVDOverlay> group)
{
  m_menuWithoutPicture = group != nullptr;
  // Hades: this runs on the thread of the player, and the dirty regions of the window manager are
  // not guarded (CDirtyRegionTracker: the thread of the interface adds, reads and removes them in
  // Process() and Render()): the change is marked on that thread, by FrameMove()
  if (m_overlays.SetNoPicture(group))
    m_menuWithoutPictureChanged = true;
}

void CRenderManager::RenderWithoutPicture()
{
  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  // the fullscreen video window owns it: a skin's video control does not get the disc's
  // full-screen graphics
  if (!gfx.IsFullScreenVideo())
    return;

  CRect view(0, 0, static_cast<float>(gfx.GetWidth()), static_cast<float>(gfx.GetHeight()));
  m_overlays.SetContainerCrop({});
  m_overlays.SetVideoRect(view, view, view);
  m_overlays.SetSubtitlePlaneOffset(std::nullopt);
  m_overlays.Render(OVERLAY::CRenderer::NO_PICTURE);
}

void CRenderManager::Render(bool clear, DWORD flags, DWORD alpha, bool gui)
{
  CSingleExit exitLock(CServiceBroker::GetWinSystem()->GetGfxContext());

  {
    std::unique_lock lock(m_statelock);
    if (m_renderState != STATE_CONFIGURED)
    {
      lock.unlock();
      // Hades: no video, and a disc shows a screen with no playlist: its graphics, over the
      // black of the fullscreen video window
      if (gui && m_menuWithoutPicture)
        RenderWithoutPicture();
      return;
    }
  }

  // Hades: the video is drawn in the GUI pass, under the GUI, also where the GUI of this frame is
  // not composited over it (KODI::RENDERING::VideoInGuiPass())
  const bool guiLayer = m_pRenderer->IsGuiLayer();
  const bool inGuiPass = KODI::RENDERING::VideoInGuiPass(
      guiLayer, m_pRenderer->UnderGuiComposite(),
      CServiceBroker::GetWinSystem()->GuiPassUncomposited());
  if (gui && (inGuiPass && !guiLayer) != m_guiPassFallback)
  {
    m_guiPassFallback = inGuiPass && !guiLayer;
    if (m_guiPassFallback)
      CLog::Log(LOGWARNING,
                "CRenderManager: the GUI is not composited over the video in this frame: the video "
                "is drawn under the GUI, whose colours are not converted for the output, until the "
                "GUI is composited again");
    else
      CLog::Log(LOGINFO, "CRenderManager: the GUI is composited over the video again");
  }
  if (!gui && inGuiPass)
    return;

  bool presented = false;
  if (!gui || inGuiPass)
  {
#ifdef HAVE_DVBRIDGE
    if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem()))
    {
      window->SetDVBridgeOverlays(m_renderDebug || m_overlays.HasVisibleOverlay(m_presentsource));
      // Hades: ... and whether the debug information is, which changes without marking the GUI
      // dirty: the GUI pass is not left out under it (CDVGuiReuse; the subtitles mark it where they
      // change, OVERLAY::CRenderer::PrepareOverlays())
      window->SetGuiPassDebug(m_renderDebug);
      // Hades: the GUI pass was left out (CWinSystemGbmGLESContext::GuiPassReusable()): it is the
      // one that updates the renderer's areas (a change of view mode, of the window), so it is
      // done here
      if (!gui)
      {
        window->NoteVideoDrawnInRenderEx();
        if (window->GuiPassSkipped())
          m_pRenderer->Update();
      }
    }
#endif
#ifdef HAVE_DVBRIDGE
    // Hades: the pictures queued after the one presented now, measured ahead where they are HDR10
    // measured as Dolby Vision (the renderer tells and does nothing else)
    {
      int ahead[NUM_BUFFERS];
      int count = 0;
      {
        std::unique_lock lock(m_presentlock);
        for (const int idx : m_queued)
          if (count < NUM_BUFFERS)
            ahead[count++] = idx;
      }
      for (int i = 0; i < count; ++i)
        m_pRenderer->MeasureAhead(ahead[i]);
    }
#endif
    // Hades: what the picture presented now is zoomed to (ActiveAreaZoom.h); while the disc is in
    // its menu (the menus of HDMV, the graphics of BD-J: CDVDInputStreamBluray::IsInMenu()), the
    // whole picture, which the menu's graphics are placed on
    {
      const ACTIVEAREA::Decision& zoom = m_Queue[m_presentsource].zoom;
      bool menu = false;
      // (3.0: the shape of the user's screen asks for it by the bars of the picture too, whatever the metadata say)
      if (zoom.Zoom() || CServiceBroker::GetWinSystem()->GetGfxContext().GetScreenShape().Any())
      {
        const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
        menu = player && player->IsInMenu();
      }
      m_pRenderer->SetActiveAreaZoom(zoom, menu);
      // Hades: and the bar under its active area, for subtitles in the black bars
      m_pRenderer->SetPictureL5Bars(m_Queue[m_presentsource].l5Height,
                                    m_Queue[m_presentsource].l5Bottom,
                                    m_Queue[m_presentsource].l5Top,
                                    m_overlays.BitmapAreaWanted());
      // Hades: and the shape of the picture presented, for the lens memory of a projector, while
      // that control wants it (network/ProjectorFeed.h): the frame as Kodi shows it and the bar
      // under its active picture (a renderer that does not measure bars says none)
      if (PROJECTOR::BarsWanted())
      {
        const KODI::SUBTITLES::BARS::Bar& bar = m_pRenderer->SubtitleBars();
        PROJECTOR::FeedPicture(m_pRenderer->GetAspectRatio(), std::max(bar.height, 1), bar.rows,
                               bar.how, m_pRenderer->BarsMeasured());
      }
      // Hades: and the gamut its SDR goes out in, for the picture mode of a projector (SDR in BT.2020
      // or DCI-P3 has one of its own where the user set it: network/ProjectorFeed.h)
      if (PROJECTOR::GamutWanted())
        PROJECTOR::FeedGamut(m_pRenderer->SdrGamutOut());
    }
    SPresent& m = m_Queue[m_presentsource];
#ifdef HAVE_DVBRIDGE
    // Hades: the video analyser, while it is open, measures each picture once
    if (HADES_SCOPES::IsActive())
      HADES_SCOPES::Drawing(m.serial);
#endif

    if( m.presentmethod == PRESENT_METHOD_BOB )
      PresentFields(clear, flags, alpha);
    else if( m.presentmethod == PRESENT_METHOD_BLEND )
      PresentBlend(clear, flags, alpha);
    else
      PresentSingle(clear, flags, alpha);

    presented = true;
  }

  // the just-presented region is video-only: OSD, GUI and subtitles come later
  if (presented)
    ServiceVideoCaptures();
#ifdef HAVE_DVBRIDGE
  // Hades: ... which is where the video analyser measures it while it is open (HadesScopesService.h);
  // closed, one load of an atomic
  if (presented && HADES_SCOPES::IsActive())
  {
    const SPresent& frame = m_Queue[m_presentsource];
    HADES_SCOPES::TapOutput(*m_pRenderer, frame.serial, m_discardedThrough.load(std::memory_order_relaxed),
                            frame.pts == DVD_NOPTS_VALUE ? -1.0 : frame.pts / DVD_TIME_BASE);
  }
#endif

  // Hades: ... which is where the eye of a 3D video drawn in this pass is copied to measure its
  // depth (CStereoDepthMeter): in the pass of the interface, or (HDR) in the pass after it that draws the video of
  // each eye under the interface (the view of the eye is set for it, and nothing is drawn over the video yet: the
  // subtitles drawn with it come below, the interface is composited after the passes); a pass with the view OFF
  // copies nothing
  if (presented)
  {
    CRect src;
    CRect dst;
    CRect view;
    m_pRenderer->GetVideoRect(src, dst, view);
    auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
    m_stereoDepth.AfterVideo(gfx.GetStereoView(), dst, gfx.GetWidth(), gfx.GetHeight(),
                             m_Queue[m_presentsource].pts);
  }

  // (Hades: right after the video, wherever it was drawn: in the GUI pass where its GUI is not
  // composited, VideoInGuiPass())
  if (presented && !guiLayer)
  {
    CRect src, dst, view;
    m_pRenderer->GetVideoRect(src, dst, view);
    // Hades: ... and inside the band of a scope picture, where the projector shows one (SubtitleBand())
    const bool shape = SubtitleShape(view);
    const bool band = SubtitleBand(view) || shape;
    m_overlays.SetContainerCrop(m_pRenderer->ContainerCropShown()); // (Hades: ContainerCrop.h)
    m_overlays.SetVideoRect(src, dst, view);
    // Hades: subtitles in pictures stay on the screen while the picture is zoomed to its area
    m_overlays.SetBitmapsKeptInView(m_pRenderer->ActiveAreaZoomed() || band);
    SubtitleBarsToOverlays();
    // Hades: the bitmap subtitles drawn with the video (RenderHDROverlays()) are placed in depth
    // as the others are
    m_overlays.SetSubtitlePlaneOffset(
        m_playerPort->GetSubtitlePlaneOffset(m_Queue[m_presentsource].pts));
#ifdef HAVE_DVBRIDGE
    // with native Dolby Vision output these overlays go into the DV picture
    auto* dvWindow =
        dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
    const bool dvOverlays = dvWindow && m_overlays.HasVisibleOverlay(m_presentsource) &&
                            dvWindow->BeginDVBridgeHDROverlays();
#endif
    const std::optional<CRect> hdrDrawn = m_overlays.RenderHDROverlays(m_presentsource);
#ifdef HAVE_DVBRIDGE
    if (dvOverlays)
      dvWindow->EndDVBridgeHDROverlays(
          hdrDrawn ? std::optional<std::array<float, 4>>(
                         {hdrDrawn->x1, hdrDrawn->y1, hdrDrawn->x2, hdrDrawn->y2})
                   : std::nullopt);
    // Hades: the subtitles of this frame, for the bars of the level 5 block of native Dolby Vision
    // (issue #40): where they are drawn (the pictures above, and the text, which the GUI pass draws)
    // and which subtitles are on
    if (dvWindow)
    {
      std::optional<CRect> subs = dvOverlays ? hdrDrawn : std::nullopt;
      if (const std::optional<CRect> text = m_overlays.TextDrawn())
      {
        if (subs)
          subs->Union(*text);
        else
          subs = text;
      }
      const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
      const unsigned int stream = player && player->GetSubtitleVisible()
                                      ? static_cast<unsigned int>(player->GetSubtitle() + 2)
                                      : 0u;
      dvWindow->SetDVBridgeSubtitles(
          subs ? std::optional<std::array<float, 4>>({subs->x1, subs->y1, subs->x2, subs->y2})
               : std::nullopt,
          stream);
    }
#endif
  }

  if (gui)
  {
    if (!inGuiPass)
      m_pRenderer->Update();

    CRect src, dst, view;
    m_pRenderer->GetVideoRect(src, dst, view);
    const bool shape = SubtitleShape(view);
    const bool band = SubtitleBand(view) || shape;
    m_overlays.SetContainerCrop(m_pRenderer->ContainerCropShown()); // (Hades: ContainerCrop.h)
    m_overlays.SetVideoRect(src, dst, view);
    m_overlays.SetBitmapsKeptInView(m_pRenderer->ActiveAreaZoomed() || band);
    SubtitleBarsToOverlays();
    m_overlays.SetSubtitlePlaneOffset(
        m_playerPort->GetSubtitlePlaneOffset(m_Queue[m_presentsource].pts));
    m_overlays.Render(m_presentsource);

    if (m_renderDebug)
    {
      if (m_renderDebugVideo)
      {
        DEBUG_INFO_VIDEO video = m_pRenderer->GetDebugInfo(m_presentsource);
        DEBUG_INFO_RENDER render = CServiceBroker::GetWinSystem()->GetDebugInfo();

        m_debugRenderer.SetInfo(video, render);
      }
      else
      {
        DEBUG_INFO_PLAYER info;

        m_playerPort->GetDebugInfo(info.audio, info.video, info.player);

        double refreshrate, clockspeed;
        int missedvblanks;
        // Configure() can reset the offset from the video thread.
        double syncOffset;
        {
          std::unique_lock lock(m_statelock);
          syncOffset = m_clockSync.m_syncOffset;
        }
        info.vsync = StringUtils::Format("VSyncOff: {:.1f} latency: {:.3f}  ",
                                         syncOffset / 1000,
                                         DVD_TIME_TO_MSEC(m_displayLatency) / 1000.0f);
        if (m_dvdClock.GetClockInfo(missedvblanks, clockspeed, refreshrate))
        {
          info.vsync += StringUtils::Format("VSync: refresh:{:.3f} missed:{} speed:{:.3f}%",
                                            refreshrate, missedvblanks, clockspeed * 100);
        }

        m_debugRenderer.SetInfo(info);
      }

      m_debugRenderer.Render(src, dst, view);

      m_debugTimer.Set(1000ms);
      m_renderedDebugOverlay = true;
    }
  }

  const SPresent& m = m_Queue[m_presentsource];

  {
    std::unique_lock lock(m_presentlock);

    if (m_presentstep == PRESENT_FRAME)
    {
      if (m.presentmethod == PRESENT_METHOD_BOB)
        m_presentstep = PRESENT_FRAME2;
      else
        m_presentstep = PRESENT_IDLE;
    }
    else if (m_presentstep == PRESENT_FRAME2)
      m_presentstep = PRESENT_IDLE;

    if (m_presentstep == PRESENT_IDLE)
    {
      if (!m_queued.empty())
        m_presentstep = PRESENT_READY;
    }

    m_presentevent.notifyAll();
  }
}

bool CRenderManager::IsGuiLayer()
{
  {
    std::unique_lock lock(m_statelock);

    if (!m_pRenderer)
      return false;

    if ((m_pRenderer->IsGuiLayer() && IsPresenting()) || m_renderedDebugOverlay ||
        m_overlays.HasVisibleOverlay(m_presentsource))
      return true;

    if (m_renderDebug && m_debugTimer.IsTimePast())
      return true;
  }
  return false;
}

/* simple present method */
void CRenderManager::PresentSingle(bool clear, DWORD flags, DWORD alpha)
{
  const SPresent& m = m_Queue[m_presentsource];

  if (m.presentfield == FS_BOT)
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_BOT, alpha);
  else if (m.presentfield == FS_TOP)
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_TOP, alpha);
  else
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags, alpha);
}

/* new simpler method of handling interlaced material, *
 * we just render the two fields right after each other */
void CRenderManager::PresentFields(bool clear, DWORD flags, DWORD alpha)
{
  const SPresent& m = m_Queue[m_presentsource];

  if(m_presentstep == PRESENT_FRAME)
  {
    if( m.presentfield == FS_BOT)
      m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_BOT | RENDER_FLAG_FIELD0, alpha);
    else
      m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_TOP | RENDER_FLAG_FIELD0, alpha);
  }
  else
  {
    if( m.presentfield == FS_TOP)
      m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_BOT | RENDER_FLAG_FIELD1, alpha);
    else
      m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_TOP | RENDER_FLAG_FIELD1, alpha);
  }
}

void CRenderManager::PresentBlend(bool clear, DWORD flags, DWORD alpha)
{
  const SPresent& m = m_Queue[m_presentsource];

  if( m.presentfield == FS_BOT )
  {
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_BOT | RENDER_FLAG_NOOSD, alpha);
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, false, flags | RENDER_FLAG_TOP, alpha / 2);
  }
  else
  {
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_TOP | RENDER_FLAG_NOOSD, alpha);
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, false, flags | RENDER_FLAG_BOT, alpha / 2);
  }
}

void CRenderManager::UpdateLatencyTweak()
{
  float fps = CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS();
  const bool isHDREnabled = CServiceBroker::GetWinSystem()->GetOSHDRStatus() == HDR_STATUS::HDR_ON;

  float refresh = fps;
  if (CServiceBroker::GetWinSystem()->GetGfxContext().GetVideoResolution() == RES_WINDOW)
    refresh = 0; // No idea about refresh rate when windowed, just get the default latency
  const float manual =
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->GetLatencyTweak(refresh,
                                                                                     isHDREnabled);
  m_latencyTweak = static_cast<double>(manual) + static_cast<double>(LipSyncMs(manual));
}

// Hades: "Lip sync with the sound on another output" (audiooutput.hadeslipsync, System > Audio,
// expert level, off by default; KODI::UTILS::ChooseLipSync()). Turned off and never on since Kodi
// started, only the setting is read and nothing is said: the display latency is that of
// advancedsettings.xml alone, as before. On, it is chosen again when the sound outputs or the
// display change during a video (FrameMove()); a change of the setting itself counts from the
// next video, or the next change of mode.
int CRenderManager::LipSyncMs(float manualMs)
{
  std::unique_lock lock(m_lipSyncLock);
  m_lipSyncSound = KODI::UTILS::CSoundOutputsInUse::Generation();
  m_lipSyncDisplay = KODI::UTILS::CDrivenDisplayLatency::Generation();
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const bool on = settings && settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_HADESLIPSYNC);
  m_lipSyncOn = on;
  if (!on && m_lipSyncTold.empty())
    return 0;

  uint64_t generation = 0;
  const std::vector<KODI::UTILS::SoundOutput> outputs =
      KODI::UTILS::CSoundOutputsInUse::Get(generation);
  const bool interlaced =
      (CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo().dwFlags &
       D3DPRESENTFLAG_INTERLACED) != 0;
  const KODI::UTILS::LipSyncChoice choice = KODI::UTILS::ChooseLipSync(
      on, manualMs, interlaced, KODI::UTILS::CDrivenDisplayLatency::Get(),
      KODI::UTILS::CDrivenDisplay::Get(), outputs);
  if (choice.detail != m_lipSyncTold)
  {
    CLog::Log(LOGINFO, "CRenderManager - lip sync with the sound on another output: {}",
              choice.detail);
    m_lipSyncTold = choice.detail;
  }
  return choice.ms;
}

void CRenderManager::UpdateResolution()
{
  // Hades: the requests that came (TriggerUpdateResolution(), Configure()), and those of them that a
  // choice was made for: one that comes while a choice is made is made next time, not dropped
  const unsigned int asked = m_resolutionAsked;
  if (asked != m_resolutionChosen)
  {
    // (Hades: what the choice reads, copied under m_statelock: the player's threads write it)
    float fps = 0.0f;
    int width = 0;
    int height = 0;
    bool stereo = false;
    {
      std::unique_lock lock(m_statelock);
      fps = m_fps;
      width = m_picture.iWidth;
      height = m_picture.iHeight;
      stereo = !m_picture.stereoMode.empty();
    }
    if (CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenVideo() && CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenRoot())
    {
      if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
              CSettings::SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE) != ADJUST_REFRESHRATE_OFF &&
          fps > 0.0f)
      {
        RESOLUTION res = CResolutionUtils::ChooseBestResolution(
            fps, width, height, stereo, m_nativeDVRate, m_progressive, m_wholeVideo);
        // Once a file has its mode, a mode at twice the frame rate stays: Kodi's default choice puts
        // 25 and 50 fps, 29.97 and 59.94 fps, 30 and 60 fps in the same mode, so a frame rate
        // corrected during playback (a container rate of 50 for 25p video) switches nothing.
        auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
        const RESOLUTION current = gfx.GetVideoResolution();
        // (Hades: not a 48 Hz mode made for a video of 47.952 or 48 fps, which is for that rate
        // only: "Try 48 Hz on this display", windowing/Mode48Trial.h)
        if (m_fileModeChosen && res != current && !CDisplaySettings::IsDoubled(current))
        {
          const RESOLUTION_INFO& now = gfx.GetResInfo(current);
          const RESOLUTION_INFO& next = gfx.GetResInfo(res);
          if (now.iScreenWidth == next.iScreenWidth && now.iScreenHeight == next.iScreenHeight &&
              (now.dwFlags & D3DPRESENTFLAG_MODEMASK) == (next.dwFlags & D3DPRESENTFLAG_MODEMASK) &&
              MathUtils::FloatEquals(now.fRefreshRate, fps * 2, 0.01f))
          {
            CLog::Log(LOGDEBUG, "CRenderManager::UpdateResolution - {} kept for {:.3f} fps",
                      now.strMode, fps);
            res = current;
          }
        }
        {
          // Hades: the player sets the mode of its video (a window does not take it for its own:
          // CSettingsWindowResize)
          const KODI::WINDOWING::CVideoModeChange::CScope playerSetsMode;
          gfx.SetVideoResolution(res, false);
        }
        m_fileModeChosen = true;
        UpdateLatencyTweak();
        if (m_pRenderer)
          m_pRenderer->Update();
      }
#ifdef HAVE_DVBRIDGE
      else if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
                   CSettings::SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE) == ADJUST_REFRESHRATE_OFF)
      {
        // Hades: without the adjustment of the refresh rate only the size changes: to the
        // 3840x2160 mode at the same rate that native Dolby Vision output needs, and back.
        // VideoPlayer chooses it when the stream of a first file opens. A file that is
        // opened while another still plays keeps the open video stream, and a video may go
        // to full screen after it started: nothing chose for those. Here, where the mode is
        // chosen with the adjustment, the same choice is made for them. A renderer that was
        // configured in a mode that cannot carry the transport is configured again once the
        // mode can (CLinuxRendererGLES::DVBridgeConfigChanged()).
        // Between a file and the next one the intent is the cleared one of neither: the
        // choice waits, with its trigger, until the video stream of the new file has said
        // its own (for the whole of a file that has no video).
        const int intent = m_nativeDVIntent;
        if (intent < 0)
          return;
        // (Hades: the mode of this file is chosen, as with the adjustment: ModeChosenAgain())
        m_fileModeChosen = true;
        auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
        const RESOLUTION res = CResolutionUtils::ChooseDVResolutionWithoutAdjustment(intent > 0);
        if (res != gfx.GetVideoResolution())
        {
          {
            const KODI::WINDOWING::CVideoModeChange::CScope playerSetsMode; // (Hades: as above)
            gfx.SetVideoResolution(res, false);
          }
          UpdateLatencyTweak();
          if (m_pRenderer)
            m_pRenderer->Update();
        }
      }
#endif
      m_resolutionChosen = asked;
      m_playerPort->VideoParamsChange();
    }
  }
}

void CRenderManager::TriggerUpdateResolution(float fps, int width, int height, std::string &stereomode,
                                             bool nativeDV, bool progressive)
{
  if (width)
  {
    // The stream's intent (native Dolby Vision), as SetNativeDVStream() sets it.
    m_nativeDVRate = nativeDV;
    m_nativeDVIntent = nativeDV ? 1 : 0;
    UpdateProgressive(progressive);
    // (Hades: under m_statelock, as Configure() writes them: the interface's thread reads them for
    // its choice, UpdateResolution(), and a std::string read while it is written is undefined)
    std::unique_lock lock(m_statelock);
    m_fps = fps;
    m_picture.iWidth = width;
    m_picture.iHeight = height;
    m_picture.stereoMode = stereomode;
  }
  ++m_resolutionAsked;
}

void CRenderManager::SeekHandled(const CSeekTrace::Seek& seek)
{
  std::string before;
  {
    std::unique_lock lock(m_presentlock);
    before = m_seekTrace.Handled(seek, m_addSerial);
  }
  if (!before.empty())
    CLog::Log(LOGINFO, "{}", before);
}

void CRenderManager::SeekFrameChosen(int idx)
{
  int64_t askedNs = 0;
  const std::string line = m_seekTrace.Shown(m_Queue[idx].serial, SeekTraceNowNs(), &askedNs);
  if (line.empty())
    return;
  CLog::Log(LOGINFO, "{}", line);
#ifdef HAVE_DVBRIDGE
  if (auto* dvWindow = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
          CServiceBroker::GetWinSystem()))
    dvWindow->VideoSeekShown(askedNs);
#endif
}

void CRenderManager::SeekTraceEnded()
{
  std::string line;
  {
    std::unique_lock lock(m_presentlock);
    line = m_seekTrace.Ended();
  }
  if (!line.empty())
    CLog::Log(LOGINFO, "{}", line);
}

void CRenderManager::NewFile()
{
  SeekTraceEnded();
  m_progressiveSet = false;
  m_fileModeChosen = false;
  m_nativeDVIntent = -1;
  m_nativeDVRate = false;
  m_wholeVideo = KODI::WINDOWING::WholeMultipleVideo::UNKNOWN;
}

void CRenderManager::SetWholeMultipleVideo(KODI::WINDOWING::WholeMultipleVideo video)
{
  using KODI::WINDOWING::WholeMultipleVideo;
  WholeMultipleVideo now = m_wholeVideo;
  WholeMultipleVideo next;
  do
  {
    next = now == WholeMultipleVideo::UNKNOWN ? video
                                              : KODI::WINDOWING::WholeMultipleVideoNext(now, video);
    if (next == now)
      return;
  } while (!m_wholeVideo.compare_exchange_weak(now, next));
  CLog::Log(LOGDEBUG, "CRenderManager - the video is {}, for whole-number multiples of its frame rate",
            KODI::WINDOWING::WholeMultipleVideoName(next));
}

bool CRenderManager::UpdateWholeMultipleVideo(const VideoPicture& picture)
{
  using namespace KODI::WINDOWING;
  const bool dolbyVision = picture.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION ||
                           picture.hdrTypeAlt == StreamHdrType::HDR_TYPE_DOLBYVISION ||
                           picture.doviMeasured || picture.doviConvert;
  const bool hdr10Plus = picture.hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS ||
                         picture.hdrTypeAlt == StreamHdrType::HDR_TYPE_HDR10PLUS;
  const bool hlg = picture.hdrType == StreamHdrType::HDR_TYPE_HLG ||
                   picture.color_transfer == AVCOL_TRC_ARIB_STD_B67;
  const bool pq = picture.hdrType == StreamHdrType::HDR_TYPE_HDR10 ||
                  picture.color_transfer == AVCOL_TRC_SMPTE2084;
  const WholeMultipleVideo said = WholeMultipleVideoOf(dolbyVision, hdr10Plus, hlg, pq);
  WholeMultipleVideo now = m_wholeVideo;
  WholeMultipleVideo next;
  do
  {
    next = WholeMultipleVideoNext(now, said);
    if (next == now)
      return false;
  } while (!m_wholeVideo.compare_exchange_weak(now, next));
  const bool lost = WholeMultipleVideoTakes(now) && !WholeMultipleVideoTakes(next) &&
                    CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
                        WHOLE_MULTIPLE_SETTING);
  CLog::Log(lost ? LOGINFO : LOGDEBUG,
            "CRenderManager - a picture shows that the video is {}, not {}{}",
            WholeMultipleVideoName(next), WholeMultipleVideoName(now),
            lost ? ": its display mode is chosen again, without whole-number multiples" : "");
  return lost;
}

bool CRenderManager::UpdateProgressive(bool progressive)
{
  const bool next = m_progressiveSet ? (m_progressive && progressive) : progressive;
  m_progressiveSet = true;
  if (next == m_progressive)
    return false;
  CLog::Log(LOGDEBUG, "CRenderManager - the stream is {} progressive", next ? "now" : "no longer");
  m_progressive = next;
  return true;
}

void CRenderManager::ToggleDebug()
{
  bool isEnabled = !m_renderDebug;
  if (isEnabled)
    m_debugRenderer.Initialize();
  else
    m_debugRenderer.Dispose();

  m_renderDebug = isEnabled;
  m_debugTimer.SetExpired();
  m_renderDebugVideo = false;
}

void CRenderManager::ToggleDebugVideo()
{
  bool isEnabled = !m_renderDebug;
  if (isEnabled)
    m_debugRenderer.Initialize();
  else
    m_debugRenderer.Dispose();

  m_renderDebug = isEnabled;
  m_debugTimer.SetExpired();
  m_renderDebugVideo = true;
}

void CRenderManager::SetSubtitleVerticalPosition(int value, bool save)
{
  m_overlays.SetSubtitleVerticalPosition(value, save);
}

void CRenderManager::ReadActiveArea(const VideoPicture& picture, SPresent& slot)
{
  slot.zoom = {};
  slot.l5Height = slot.l5Bottom = slot.l5Top = 0;
#ifdef HAVE_DVBRIDGE
  // Take one settings snapshot for this picture. Zoom and bar placement must agree on
  // the interpretation of its level 5 offsets, even if a measurement changes meanwhile.
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  // (3.0: or the shape of the user's screen asks for it: ACTIVEAREA::ForShape())
  const bool shape = CServiceBroker::GetWinSystem()->GetGfxContext().GetScreenShape().Any();
  const bool set = settings && settings->GetBool(CSettings::SETTING_VIDEOPLAYER_HADESACTIVEAREAZOOM);
  const bool zoom = set || shape;
  if (!zoom)
    m_activeArea.Reset();

  // Only original Dolby Vision metadata describes the film's own bars. The blocks made
  // from HDR10 and HDR10+ describe the picture's placement or a measurement instead.
  const bool original = !picture.doviMeasured && !picture.doviFromHdr10Plus && picture.doviMetadata.Data();
  const bool bars = original &&
                    (shape || PROJECTOR::BarsWanted() || HADES_SCOPES::IsActive() ||
                     m_overlays.BitmapAreaWanted() ||
                     (settings &&
                      KODI::SUBTITLES::BARS::ModeOf(settings->GetInt(CSettings::SETTING_SUBTITLES_HADESBARS)) !=
                          KODI::SUBTITLES::BARS::Mode::POSITION));
  if (!zoom && !bars)
    return;

  ACTIVEAREA::Picture p;
  p.width = static_cast<int>(picture.iWidth);
  p.height = static_cast<int>(picture.iHeight);
  p.timed = picture.pts != DVD_NOPTS_VALUE;
  p.seconds = p.timed ? picture.pts / DVD_TIME_BASE : 0.0;
  if (!original)
    p.noArea = ACTIVEAREA::OFF_NO_METADATA;
  else
  {
    int area[4] = {};
    unsigned int offsets[4] = {};
    bool cut = false;
    p.noArea = dvbridge_l5_area(picture.doviMetadata.Data(), picture.doviMetadata.Size(), p.width,
                                p.height, CDVBridgeGLES::L5OfPicture(picture.doviVideo), area, &cut,
                                offsets);
    p.sceneCut = cut;
    p.area = {area[0], area[1], area[2], area[3]};
    if (!p.noArea && CDVBridgeGLES::L5LeftAside(picture.doviVideo, offsets))
      p.noArea = ACTIVEAREA::OFF_MEASURED;
    if (bars && !p.noArea && area[3] > area[1])
    {
      slot.l5Height = p.height;
      slot.l5Bottom = p.height - area[3];
      slot.l5Top = area[1];
    }
  }
  if (zoom)
  {
    slot.zoom = m_activeArea.Next(p);
    slot.zoom.byShape = !set;
  }
#endif
}

void CRenderManager::SubtitleBarsToOverlays()
{
  // Hades: subtitles in the black bars (SubtitleBars.h): the bar of the picture presented, with the
  // setting; nothing moves while the disc is in its menu (CDVDInputStreamBluray::IsInMenu()), whose
  // graphics are placed on the whole picture (asked only with the setting on)
  const bool on = m_pRenderer->SubtitleBarsOn();
  const bool bitmap = m_overlays.BitmapAreaWanted();
  bool menu = false;
  if (on || bitmap)
  {
    const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
    menu = player ? player->IsInMenu() : bitmap;
  }
  m_overlays.SetSubtitleBars(on, m_pRenderer->SubtitleBars(), menu,
                             m_pRenderer->SubtitlesInPicture(), m_pRenderer->SubtitleBarsTop());
}

bool CRenderManager::AddVideoPicture(const VideoPicture& picture, volatile std::atomic_bool& bStop, EINTERLACEMETHOD deintMethod, bool wait)
{
  std::unique_lock lock(m_presentlock);

  if (m_free.empty())
    return false;

  int index = m_free.front();

  {
    std::unique_lock lock(m_datalock);
    if (!m_pRenderer)
      return false;

    m_pRenderer->AddVideoPicture(picture, index);
  }


  // set fieldsync if picture is interlaced
  EFIELDSYNC displayField = FS_NONE;
  if (picture.iFlags & DVP_FLAG_INTERLACED)
  {
    if (deintMethod != EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE)
    {
      if (picture.iFlags & DVP_FLAG_TOP_FIELD_FIRST)
        displayField = FS_TOP;
      else
        displayField = FS_BOT;
    }
  }

  EPRESENTMETHOD presentmethod = PRESENT_METHOD_SINGLE;
  if (deintMethod == VS_INTERLACEMETHOD_NONE)
  {
    presentmethod = PRESENT_METHOD_SINGLE;
    displayField = FS_NONE;
  }
  else
  {
    if (displayField == FS_NONE)
      presentmethod = PRESENT_METHOD_SINGLE;
    else
    {
      if (deintMethod == VS_INTERLACEMETHOD_RENDER_BLEND)
        presentmethod = PRESENT_METHOD_BLEND;
      else if (deintMethod == VS_INTERLACEMETHOD_RENDER_BOB)
        presentmethod = PRESENT_METHOD_BOB;
      else
      {
        if (!m_pRenderer->WantsDoublePass())
          presentmethod = PRESENT_METHOD_SINGLE;
        else
          presentmethod = PRESENT_METHOD_BOB;
      }
    }
  }


  SPresent& m = m_Queue[index];
  m.presentfield = displayField;
  m.presentmethod = presentmethod;
  m.pts = picture.pts;
  m.serial = ++m_addSerial; // (Hades: CSeekTrace)
  m.sideData = picture.sideData;
  ReadActiveArea(picture, m);
  // (Hades: overlays picked for another picture are not this one's: OverlaySelection.h)
  if (m.overlays.valid && m.overlays.pts != picture.pts)
    m.overlays = {};
  m_queued.push_back(m_free.front());
  m_free.pop_front();
  m_playerPort->UpdateRenderBuffers(m_queued.size(), m_discard.size(), m_free.size());

  // signal to any waiters to check state
  if (m_presentstep == PRESENT_IDLE)
  {
    m_presentstep = PRESENT_READY;
    m_presentevent.notifyAll();
  }

  if (wait)
  {
    m_forceNext = true;
    XbmcThreads::EndTime<> endtime(200ms);
    while (m_presentstep == PRESENT_READY)
    {
      m_presentevent.wait(lock, 20ms);
      if(endtime.IsTimePast() || bStop)
      {
        if (!bStop)
        {
          CLog::Log(LOGWARNING, "CRenderManager::AddVideoPicture - timeout waiting for render");
        }
        break;
      }
    }
    m_forceNext = false;
  }

  return true;
}

void CRenderManager::AddOverlay(std::shared_ptr<CDVDOverlay> o, double pts)
{
  int idx;
  {
    std::unique_lock lock(m_presentlock);
    if (m_free.empty())
      return;
    idx = m_free.front();
  }
  std::unique_lock lock(m_datalock);
  m_overlays.AddOverlay(std::move(o), pts, idx);
}

void CRenderManager::AddOverlays(KODI::VIDEOPLAYER::OverlayPick pick)
{
  const KODI::VIDEOPLAYER::ShownOverlays shown{KODI::VIDEOPLAYER::Shown(pick)};
  int idx;
  {
    std::unique_lock lock(m_presentlock);
    if (m_free.empty())
      return;
    idx = m_free.front();
    m_Queue[idx].overlays = std::move(pick);
  }
  std::unique_lock lock(m_datalock);
  for (const auto& [overlay, pts] : shown)
    m_overlays.AddOverlay(overlay, pts, idx);
}

void CRenderManager::SetOverlayContainer(CDVDOverlayContainer* container)
{
  m_overlayContainer = container;
}

void CRenderManager::SetSubtitlesShown(bool on)
{
  std::unique_lock lock(m_subtitleChoiceLock);
  if (m_subtitleChoice.on == on)
    return;
  m_subtitleChoice.on = on;
  ++m_subtitleChoice.stamp;
}

void CRenderManager::SetSubtitleDelay(double delay)
{
  std::unique_lock lock(m_subtitleChoiceLock);
  if (m_subtitleChoice.delay == delay)
    return;
  m_subtitleChoice.delay = delay;
  ++m_subtitleChoice.stamp;
}

KODI::VIDEOPLAYER::SubtitleChoice CRenderManager::SubtitleChoiceNow() const
{
  std::unique_lock lock(m_subtitleChoiceLock);
  return m_subtitleChoice;
}

std::vector<int> CRenderManager::HeldPictures() const
{
  const auto in = [](const std::deque<int>& slots, int idx)
  { return std::find(slots.begin(), slots.end(), idx) != slots.end(); };

  std::vector<int> held;
  if (!in(m_free, m_presentsource) && !in(m_discard, m_presentsource) &&
      !in(m_queued, m_presentsource))
    held.push_back(m_presentsource);
  held.insert(held.end(), m_queued.begin(), m_queued.end());
  return held;
}

void CRenderManager::RefreshOverlaysInPause()
{
  CDVDOverlayContainer* const container{m_overlayContainer};
  if (!container || !m_dvdClock.IsPaused())
    return;

  const KODI::VIDEOPLAYER::SubtitleChoice choice{SubtitleChoiceNow()};
  const uint64_t changes{container->Changes()};
  struct Held
  {
    int idx;
    uint64_t serial;
    KODI::VIDEOPLAYER::OverlayPick pick;
  };
  std::vector<Held> again;
  {
    std::unique_lock lock(m_presentlock);
    for (const int idx : HeldPictures())
    {
      if (KODI::VIDEOPLAYER::PicksAgain(m_Queue[idx].overlays, choice, changes))
        again.push_back({idx, m_Queue[idx].serial, m_Queue[idx].overlays});
    }
  }
  if (again.empty())
    return;

  // (the lock of the container is not taken under those of this manager)
  for (Held& held : again)
    held.pick = KODI::VIDEOPLAYER::PickAgain(*container, held.pick, choice);

  bool changed{false};
  {
    std::unique_lock lock(m_presentlock);
    std::unique_lock lock2(m_datalock);
    const std::vector<int> stillHeld{HeldPictures()};
    for (Held& held : again)
    {
      // (a picture let go meanwhile, or another in its slot, which picked on its own)
      if (std::find(stillHeld.begin(), stillHeld.end(), held.idx) == stillHeld.end() ||
          m_Queue[held.idx].serial != held.serial || !m_Queue[held.idx].overlays.valid)
        continue;
      if (m_overlays.SetOverlays(held.idx, KODI::VIDEOPLAYER::Shown(held.pick)))
        changed = true;
      m_Queue[held.idx].overlays = std::move(held.pick);
    }
  }
  if (changed)
    OVERLAY::MarkDirty();
}

bool CRenderManager::Supports(ERENDERFEATURE feature) const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    return m_pRenderer->Supports(feature);
  else
    return false;
}

bool CRenderManager::Supports(ESCALINGMETHOD method) const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    return m_pRenderer->Supports(method);
  else
    return false;
}

int CRenderManager::WaitForBuffer(volatile std::atomic_bool& bStop,
                                  std::chrono::milliseconds timeout)
{
  std::unique_lock lock(m_presentlock);

  // check if gui is active and discard buffer if not
  // this keeps videoplayer going
  if (!m_bRenderGUI || !g_application.GetRenderGUI())
  {
    m_bRenderGUI = false;
    double presenttime = 0;
    double clock = m_dvdClock.GetClock();
    if (!m_queued.empty())
    {
      int idx = m_queued.front();
      presenttime = m_Queue[idx].pts;
    }
    else
      presenttime = clock + 0.02;

    auto sleeptime = std::chrono::milliseconds(static_cast<int>((presenttime - clock) * 1000));
    if (sleeptime < 0ms)
      sleeptime = 0ms;
    sleeptime = std::min(sleeptime, 20ms);
    m_presentevent.wait(lock, sleeptime);
    DiscardBuffer();
    return 0;
  }

  XbmcThreads::EndTime<> endtime{timeout};
  while(m_free.empty())
  {
    m_presentevent.wait(lock, std::min(50ms, timeout));
    if (endtime.IsTimePast() || bStop)
    {
      return -1;
    }
  }

  // make sure overlay buffer is released, this won't happen on AddOverlay
  m_overlays.Release(m_free.front());
  m_Queue[m_free.front()].overlays = {}; // (Hades: OverlaySelection.h)

  // return buffer level
  return m_queued.size() + m_discard.size();
}

void CRenderManager::PrepareNextRender()
{
  if (m_queued.empty())
  {
    CLog::Log(LOGERROR, "CRenderManager::PrepareNextRender - asked to prepare with nothing available");
    m_presentstep = PRESENT_IDLE;
    m_presentevent.notifyAll();
    return;
  }

  const bool beforeSync = !m_showVideo;
  if (beforeSync && !m_forceNext)
    return;

  const double frameOnScreen = m_dvdClock.GetClock();
  const double frametime =
      1.0 / static_cast<double>(CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS()) *
      DVD_TIME_BASE;

  // Hades: with the clock sync on, the frames are chosen as many whole refresh periods later than
  // the display latency says as the window system measured them to reach the screen sooner
  // (CMeasuredLatency): what is seen against what is heard is then what that latency means. With it
  // off, half a period sooner than that, so that they start around their sound
  double measuredMs = 0.0;
#ifdef HAVE_DVBRIDGE
  auto* const gbmWindow =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  if (gbmWindow)
    measuredMs = gbmWindow->MeasuredLatencyMs(m_clockSync.m_enabled);
#endif

  m_displayLatency = DVD_MSEC_TO_TIME(
      m_latencyTweak +
      static_cast<double>(CServiceBroker::GetWinSystem()->GetGfxContext().GetDisplayLatency()) -
      m_videoDelay -
      static_cast<double>(CServiceBroker::GetWinSystem()->GetFrameLatencyAdjustment()) -
      measuredMs);

  // While the clock is paused, frameOnScreen does not advance, so adding the display
  // latency would pick a frame ahead of the one actually shown. That only holds for
  // renderers that draw the video into our framebuffer and re-pick every refresh.
  // Renderers that hand frames to a hardware plane queue (VideoBypassesFramebuffer)
  // cannot take a released frame back: frames released without the latency during an
  // internal pause (caching, display reset) keep that lead and video stays ahead of audio.
  const bool clockPaused = m_dvdClock.IsPaused();
  const bool isPaused = clockPaused && !(m_pRenderer && m_pRenderer->VideoBypassesFramebuffer());
  double renderPts = frameOnScreen;
  if (!isPaused)
    renderPts += m_displayLatency;

  // Hades: a picture timed later than one queued after it that is already due (a damaged
  // timestamp far ahead) would hold the whole queue until the clock reached it: it goes
  // (RenderQueueOrder.h). Not in reverse, where the queue runs backwards.
  if (!m_forceNext && m_dvdClock.GetClockSpeed() > 0 && m_queued.size() > 1)
  {
    std::vector<double> queuedPts;
    queuedPts.reserve(m_queued.size());
    for (const int idx : m_queued)
      queuedPts.push_back(m_Queue[idx].pts);
    for (size_t drop = KODI::RENDERQUEUE::OutOfOrderHead(queuedPts, renderPts); drop > 0; --drop)
    {
      CLog::Log(LOGWARNING,
                "CRenderManager::PrepareNextRender - a picture timed {:.3f} s, later than the ones "
                "queued behind it that are due at {:.3f} s (a damaged timestamp), is left out",
                m_Queue[m_queued.front()].pts / DVD_TIME_BASE, renderPts / DVD_TIME_BASE);
      m_discard.push_back(m_queued.front());
      m_queued.pop_front();
      m_QueueSkip++;
    }
  }

  // GetClockSpeed() keeps the last speed while paused, so check the clock itself;
  // isPaused is always false for renderers that bypass the framebuffer.
  const double nextFramePts =
      (!clockPaused && m_dvdClock.GetClockSpeed() < 0) ? renderPts : m_Queue[m_queued.front()].pts;

  if (m_clockSync.m_enabled)
  {
    // Hades: the samples taken on one branch, so that their mean is the offset of the frames from
    // the refreshes and not a mixture of two branches a period apart (CVsyncPhase); none while the
    // clock stands, when the latency is not in renderPts and the offset is not shown
    double average = 0.0;
    if (!isPaused &&
        m_clockSync.m_phase.Add(fmod(renderPts - nextFramePts, frametime), frametime, average))
    {
      m_clockSync.m_syncOffset = average;
      m_dvdClock.SetVsyncAdjust(-average);
    }
    if (!isPaused)
      renderPts += frametime / 2 - m_clockSync.m_syncOffset;
  }
  else
  {
    m_dvdClock.SetVsyncAdjust(0);
  }

  CLog::LogFC(LOGDEBUG, LOGAVTIMING,
              "frameOnScreen: {:f} renderPts: {:f} nextFramePts: {:f} -> diff: {:f}  render: {} "
              "forceNext: {}",
              frameOnScreen, renderPts, nextFramePts, (renderPts - nextFramePts),
              renderPts >= nextFramePts, m_forceNext);

  bool combined = false;
  if (m_presentsourcePast >= 0)
  {
    m_discard.push_back(m_presentsourcePast);
    m_presentsourcePast = -1;
    combined = true;
  }

#ifdef HAVE_DVBRIDGE
  // Hades: when the player's clock calls for the frame chosen, by the steady clock, for the window
  // system to tell how long after it the frame was flipped (CPresentLag). Only while the clock runs
  // at the speed of the video: paused, or fast, there is no such time.
  const auto chosen = [&](double pts, int skipped)
  {
    const double speed = m_dvdClock.GetClockSpeed();
    if (isPaused || pts == DVD_NOPTS_VALUE || speed < 0.9 || speed > 1.1)
      return;
    if (auto* dvWindow = gbmWindow)
    {
      // (Hades: how the pictures keep up, for the clock of the GPU: GPUPOWER::CPaceWindow)
      dvWindow->VideoPictureChosen(skipped, static_cast<int>(m_queued.size()));
      const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count();
      const int64_t dueNs =
          nowNs + static_cast<int64_t>((pts - frameOnScreen) / DVD_TIME_BASE * 1e9);
      // (Hades: the audio engine is to play the sound of pts when the clock with its adjustment to
      // the refreshes reaches it, CAudioSinkAE::GetClock(): that much sooner than dueNs; it plays
      // it sooner still by as much as it measured the sound ahead of that clock, which it leaves
      // there without resampling while it is within the player's limit. Not known: no sound, or
      // none placed yet, and no time for it)
      const int64_t clockSoundNs =
          dueNs - static_cast<int64_t>(m_dvdClock.GetVsyncAdjust() / DVD_TIME_BASE * 1e9);
      double heard = 0.0;
      const int64_t soundNs = m_dvdClock.GetAudioSyncError(heard)
                                  ? clockSoundNs - static_cast<int64_t>(heard / DVD_TIME_BASE * 1e9)
                                  : 0;
      // (Hades: ... and, with the clock sync on, when it is played by the display latency alone:
      // without what the latency tweak, the audio offset and the measured correction move, which
      // is what CMeasuredLatency measures. The clock sync moves the sound so that this is the time
      // of the choice and that latency after it: which is what it is without the sync, where the
      // sound stays, and each frame is chosen at another part of a refresh period from its own)
      const int64_t modelNs =
          m_clockSync.m_enabled
              ? clockSoundNs -
                    static_cast<int64_t>(
                        (m_latencyTweak - static_cast<double>(m_videoDelay) - measuredMs) * 1e6)
              : nowNs + static_cast<int64_t>(dvWindow->LagLatencyMs() * 1e6);
      // (Hades: ... with the settings of the user that the A/V offset has in it, the model not)
      dvWindow->VideoFrameChosen(dueNs, soundNs, modelNs,
                                 {static_cast<double>(m_videoDelay), m_latencyTweak.load()});
    }
  };
#endif

  if (renderPts >= nextFramePts || m_forceNext)
  {
    // see if any future queued frames are already due
    auto iter = m_queued.begin();
    int idx = *iter;
    ++iter;
    while (iter != m_queued.end())
    {
      // the slot for rendering in time is [pts .. (pts +  x * frametime)]
      // renderer/drivers have internal queues, being slightly late here does not mean that
      // we are really late. The likelihood that we recover decreases the greater m_lateframes
      // get. Skipping a frame is easier than having decoder dropping one (lateframes > 10)
      double x = (m_lateframes <= 6) ? 0.98 : 0;
      if (renderPts < m_Queue[*iter].pts + x * frametime)
        break;
      idx = *iter;
      ++iter;
    }

    // skip late frames
    const int skippedBefore = m_QueueSkip; // (Hades: what this choice skips is told, CSkipsTold)
    while (m_queued.front() != idx)
    {
      if (m_presentsourcePast >= 0)
        m_discard.push_back(m_presentsourcePast);

      // GL can blend the last late picture with the one chosen. GLES and DRM PRIME
      // only draw the one chosen. Keep the buffer lifetime and count each omission here.
      if (m_presentsourcePast >= 0 || m_ignoresPastPicture)
      {
        // (Hades: before the first picture of the video is shown, a picture left out is one that
        // came due while the output was not showing frames yet, counted apart: StartSkips.h)
        if (!m_startSkips.Skipped())
          m_QueueSkip++;
      }
      m_presentsourcePast = m_queued.front();
      m_queued.pop_front();
    }

    // The first picture can be forced out before the player aligns the clock with it.
    // Its distance from the old clock says nothing about delivery in the new queue.
    const int lateframes = beforeSync ? 0
                                      : static_cast<int>((renderPts - m_Queue[idx].pts) *
                                                         static_cast<double>(m_fps / DVD_TIME_BASE));
    if (lateframes)
      m_lateframes += lateframes;
    else
      m_lateframes = 0;

    // (Hades: the first picture of the video shown: what was left out before it is said, once)
    if (const auto said = m_startSkips.Shown(renderPts - m_Queue[idx].pts); !said.empty())
      CLog::Log(LOGINFO, "CRenderManager: {}", said);
    // (Hades: and what this choice skipped while the video plays, with what came before it)
    if (const auto told = m_skipsTold.Chosen(std::chrono::steady_clock::now(),
                                             m_QueueSkip - skippedBefore,
                                             renderPts - m_Queue[idx].pts, frametime / 1000.0,
                                             m_fps > 0.0f ? 1000.0 / static_cast<double>(m_fps) : 0.0, m_QueueSkip,
                                             frameOnScreen, m_dvdClock.GetClockSpeed());
        !told.empty())
      CLog::Log(LOGINFO, "CRenderManager: {}", told);
    m_presentstep = PRESENT_FLIP;
    m_discard.push_back(m_presentsource);
    m_presentsource = idx;
    SideDataChosen(idx);
    m_queued.pop_front();
    m_presentpts = m_Queue[idx].pts - m_displayLatency;
#ifdef HAVE_DVBRIDGE
    chosen(m_Queue[idx].pts, m_QueueSkip - skippedBefore);
#endif
    SeekFrameChosen(idx);
    m_presentevent.notifyAll();

    m_playerPort->UpdateRenderBuffers(m_queued.size(), m_discard.size(), m_free.size());
  }
  else if (!combined && renderPts > (nextFramePts - frametime))
  {
    m_lateframes = 0;
    m_presentstep = PRESENT_FLIP;
    if (const auto said = m_startSkips.Shown(renderPts - m_Queue[m_queued.front()].pts); !said.empty())
      CLog::Log(LOGINFO, "CRenderManager: {}", said);
    m_skipsTold.Chosen(std::chrono::steady_clock::now(), 0, 0.0, frametime / 1000.0,
                       m_fps > 0.0f ? 1000.0 / static_cast<double>(m_fps) : 0.0, m_QueueSkip, frameOnScreen,
                       m_dvdClock.GetClockSpeed());
    m_presentsourcePast = m_presentsource;
    m_presentsource = m_queued.front();
    SideDataChosen(m_presentsource);
    m_queued.pop_front();
    m_presentpts = m_Queue[m_presentsource].pts - m_displayLatency - frametime / 2;
#ifdef HAVE_DVBRIDGE
    chosen(m_Queue[m_presentsource].pts, 0);
#endif
    SeekFrameChosen(m_presentsource);
    m_presentevent.notifyAll();
  }
}

void CRenderManager::DiscardBuffer()
{
#ifdef HAVE_DVBRIDGE
  if (auto* dvWindow = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
          CServiceBroker::GetWinSystem()))
    dvWindow->DVBridgeDiscarded();
#endif
  std::unique_lock lock2(m_presentlock);

  while(!m_queued.empty())
  {
    m_discard.push_back(m_queued.front());
    m_queued.pop_front();
  }
  m_discardedThrough.store(m_addSerial, std::memory_order_relaxed);
  // A seek or decoder restart discards the old queue. As on configuration, give the
  // new pictures their normal grace interval and stop asking the decoder for drops.
  m_lateframes = -1;
  // Hades: the player's flush (a seek, a decoder reset or reopened): the first picture after it is
  // zoomed to its own area, without waiting for the pictures before it (ActiveAreaZoom.h)
  m_activeArea.Reset();
#ifdef HAVE_DVBRIDGE
  // Hades: ... and it takes what was measured of the display latency until it (CMeasuredLatency),
  // where the picture changes anyway: FrameMove() commits it on the main thread before a picture
  // after it is chosen. A seek comes here, not to Flush(): up to 1.2.3 a measurement said "from the
  // next video or seek on" and a seek did not take it (the owner's Carrie and Avatar kept a period
  // before their sound through every seek)
  m_latencyDiscarded = true;
#endif

  if(m_presentstep == PRESENT_READY)
    m_presentstep = PRESENT_IDLE;
  m_presentevent.notifyAll();
}

bool CRenderManager::GetStats(int &lateframes, double &pts, int &queued, int &discard)
{
  std::unique_lock lock(m_presentlock);
  lateframes = m_lateframes / 10;
  pts = m_presentpts;
  queued = m_queued.size();
  discard  = m_discard.size();
  return true;
}

std::optional<double> CRenderManager::AlignClock(double clock,
                                                 std::optional<double> pts,
                                                 bool again)
{
#ifdef HAVE_DVBRIDGE
  const auto* window =
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  if (!window || !ClockSyncFits())
    return std::nullopt;
  const auto refresh = window->LastRefresh();
  if (!refresh)
    return std::nullopt;
  const auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  const double period = DVD_TIME_BASE / static_cast<double>(gfx.GetFPS());
  // (the mode on the output is not the one that the pictures are paced by)
  if (std::abs(static_cast<double>(refresh->period) / 1000.0 - period) > 0.01 * period)
    return std::nullopt;
  // (a video faster than its mode: two of its pictures are less than a refresh apart)
  if (static_cast<double>(m_fps) > 1.01 * static_cast<double>(gfx.GetFPS()))
    return std::nullopt;

  std::unique_lock lock(m_presentlock);
  if (!pts)
  {
    // (any picture of the video tells it: they are whole periods apart)
    if (m_queued.empty() && !m_startSkips.FirstShown())
      return std::nullopt;
    pts = m_Queue[m_queued.empty() ? m_presentsource : m_queued.front()].pts;
  }
  if (*pts == DVD_NOPTS_VALUE)
    return std::nullopt;
  if (again)
  {
    m_clockSync.m_phase.Reset();
    m_clockSync.m_syncOffset = 0;
    m_dvdClock.SetVsyncAdjust(0);
  }
  // (as PrepareNextRender(), without what is always whole periods: the way of presenting native
  // output and what was measured of the latency)
  const double latency = DVD_MSEC_TO_TIME(
      m_latencyTweak + static_cast<double>(gfx.GetDisplayLatency()) - m_videoDelay);
  const double sinceRefresh =
      static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                              std::chrono::steady_clock::now().time_since_epoch())
                              .count() -
                          refresh->ns) /
      1000.0;
  return KODI::RENDERQUEUE::ClockBackBy(clock, sinceRefresh, latency, *pts,
                                        m_clockSync.m_syncOffset, period);
#else
  return std::nullopt;
#endif
}

void CRenderManager::CheckEnableClockSync()
{
  if (ClockSyncFits())
  {
    m_clockSync.m_enabled = true;
  }
  else
  {
    m_clockSync.m_enabled = false;
    m_dvdClock.SetVsyncAdjust(0);
  }

  m_playerPort->UpdateClockSync(m_clockSync.m_enabled);
}

bool CRenderManager::ClockSyncFits()
{
  // refresh rate can be a multiple of video fps
  double diff = 1.0;

  if (m_fps != 0)
  {
    double fps = static_cast<double>(m_fps);
    double refreshrate, clockspeed;
    int missedvblanks;
    if (m_dvdClock.GetClockInfo(missedvblanks, clockspeed, refreshrate))
    {
      fps *= clockspeed;
    }

    diff = static_cast<double>(CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS()) / fps;
    if (diff < 1.0)
      diff = 1.0 / diff;

    // Calculate distance from nearest integer proportion
    diff = std::abs(std::round(diff) - diff);
  }

  return diff < 0.0005;
}
