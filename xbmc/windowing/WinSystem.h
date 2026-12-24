/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "HDRFrame.h"
#include "HDRStatus.h"
#include "OSScreenSaver.h"
#include "Resolution.h"
#include "VideoSizeMode.h"
#include "VideoSync.h"
#include "WinEvents.h"
#include "cores/VideoPlayer/VideoRenderers/DebugInfo.h"
#include "guilib/DirtyRegion.h"
#include "guilib/DispResource.h"
#include "rendering/RenderSystemTypes.h"
#include "utils/DisplayInfo.h"
#include "utils/HDRCapabilities.h"

#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

inline constexpr const char* OUTPUT_NAME_DEFAULT = "Default";

struct RESOLUTION_WHR
{
  // user-defined ctor required for XCode 15.2 and emplace_back
  RESOLUTION_WHR(int newWidth,
                 int newHeight,
                 int screenWidth,
                 int screenHeight,
                 int newflags,
                 int newIdx,
                 std::string&& newId);
  int width;
  int height;
  int m_screenWidth;
  int m_screenHeight;
  int flags; //< only D3DPRESENTFLAG_MODEMASK flags
  int ResInfo_Index;
  std::string id;
};

struct REFRESHRATE
{
  float RefreshRate;
  int   ResInfo_Index;
};

class CDPMSSupport;
class CGraphicContext;
class CRenderSystemBase;
class IRenderLoop;
class CVideoReferenceClock;

struct VideoPicture;
namespace KODI::RENDERING::CAPTURE
{
struct CaptureResult;
}

class CWinSystemBase
{
public:
  CWinSystemBase();
  virtual ~CWinSystemBase();

  static std::unique_ptr<CWinSystemBase> CreateWinSystem();

  // Access render system interface
  virtual CRenderSystemBase *GetRenderSystem() { return nullptr; }

  virtual const std::string GetName() { return "platform default"; }

  // windowing interfaces
  virtual bool InitWindowSystem();
  virtual bool DestroyWindowSystem();
  virtual bool CreateNewWindow(const std::string& name, bool fullScreen, RESOLUTION_INFO& res) = 0;
  virtual bool DestroyWindow(){ return false; }
  virtual bool ResizeWindow(int newWidth, int newHeight, int newLeft, int newTop) = 0;
  virtual bool SetFullScreen(bool fullScreen, RESOLUTION_INFO& res, bool blankOtherDisplays) = 0;
  /*!
   * \brief Hades: a change to another resolution than the one that is set, both full screen, where
   *        the output of the new one is on the screen already (CGraphicContext::
   *        SetVideoResolutionInternal())
   * \param res the new resolution (its 3D output, where it has one)
   * \return whether it was set in place: nothing of the output changes with it, so the display is
   *         not set again and no one is told of a change. False: res is set as any other
   *         (SetFullScreen())
   */
  virtual bool SetResolutionInPlace(RESOLUTION_INFO& res) { return false; }
  virtual void SetDirtyRegions(const CDirtyRegionList& dirtyRegionsList) {}
  virtual int GetBufferAge() { return 2; }
  //! \brief Bits per color channel of the presented output.
  virtual int GetOutputBitDepth() const { return 8; }
  //! \brief Hades: bits per color channel of the codes that what is drawn becomes, for the limited
  //! range that Kodi makes itself (utils/LimitedRange.h): those of the output, or of its link where
  //! the output has floating-point components.
  virtual int GetOutputCodeBits() const { return GetOutputBitDepth(); }
  //! \brief The presented output has floating-point components: nothing clamps what is drawn
  //! to it.
  virtual bool HasFloatOutput() const { return false; }
  //! \brief Video of more than 8 bits can go out through an output of floating-point components
  //! here: the setting for it is shown.
  virtual bool SupportsFloatOutput() const { return false; }
  //! \brief Hades: the driver of the output takes the choice of HDR in YCbCr 4:2:0 at 10 bits
  //! where RGB would be 8 bits (the connector property DVBRIDGE_HDR_YCBCR420): the setting for it
  //! is shown.
  virtual bool SupportsHDRYCbCr420Choice() const { return false; }
  //! \brief Hades: the depth of the link for HDR10 and HLG can be held at 8 bits on this output
  //! (nvidia-drm: "max bpc", with NV_OUTPUT_BPC to say what it then is): the setting for it is shown.
  virtual bool SupportsHDRDepthChoice() const { return false; }
  //! \brief Hades: the output has the connector property "color format" (amdgpu, Linux 7.3): the
  //! setting of the colour format is shown.
  virtual bool SupportsOutputFormatChoice() const { return false; }
  //! \brief Hades: the driver makes the full and the limited range of RGB on this output (the
  //! connector property "Broadcast RGB"): the setting of the colour range of HDR is shown.
  virtual bool SupportsHdrRangeChoice() const { return false; }
  //! \brief Hades: the connector has DVBRIDGE_HDR10_TUNNEL_LAB (HDR as YCbCr 4:2:2 at 12 bits over
  //! the
  //! tunnel, i915 and amdgpu): the setting of it is shown.
  virtual bool SupportsHdr10TunnelChoice() const { return false; }
  //! \brief Hades (2.0): amdgpu on a display core that has the tunnel (DCN): the setting of HDR as
  //! RGB at 12 bits is shown (windowing/gbm/DeepRgb.h)
  virtual bool SupportsDeepRgbChoice() const { return false; }
  //! \brief Hades: Kodi can set the depth of the link ("max bpc") on this output by the user's
  //! choice (not nvidia-drm, which has its own setting for HDR): the setting for it is shown.
  virtual bool SupportsMaxBitsChoice() const { return false; }
  //! \brief Hades (2.0): an output of amdgpu on a DisplayPort connector that says whether a passive
  //! dual-mode adaptor is behind it: the setting of deep colour through such an adaptor is shown
  //! (windowing/gbm/LinkDepth.h)
  virtual bool SupportsPassiveDeepChoice() const { return false; }
  //! \brief Hades: the connector has NV_HDMI_VRR_OFF (nvidia-drm): Kodi can leave HDMI VRR off in
  //! the mode sets it makes, by the user's choice: the setting for it is shown.
  virtual bool SupportsHdmiVrrChoice() const { return false; }
  //! Hades: the output has DRM's "content type": the setting of the content type is shown
  virtual bool SupportsContentTypeChoice() const { return false; }
  //! \brief Hades: "Video at its own rate with VRR" (windowing/gbm/VrrVideo.h): the output offers
  //! VRR (vrr_capable is 1): the setting for it is shown.
  virtual bool SupportsVrrVideoChoice() const { return false; }
  virtual bool SupportsAmdHdr10PlusVrr() const { return false; }
  //! \brief Hades: the output is a connector that sends HDR10+ only on request, and its display
  //! declares HDR10+: the setting for it is shown.
  virtual bool SupportsHdr10PlusDpChoice() const { return false; }
  //! \brief Hades: whether a video goes at its own rate with VRR in the mode of the menus, which
  //! gui is then set to: Kodi's choice of a mode ends there (CResolutionUtils::ChooseBestResolution()).
  //! Asked before Kodi's choice (automatic false: the setting at "Always") and after it, with gui
  //! Kodi's choice (automatic true: "Where the display has no mode at the video's rate",
  //! VRR_VIDEO::Automatic()). With sized a resolution (not RES_INVALID), the video goes at its own
  //! rate in that mode of its size instead of the menus' ("Adjust display resolution",
  //! VIDEO_SIZE::ChooseForVrr()), which gui is then set to.
  //! Any thread.
  virtual bool TakeVideoAtOwnRate(float fps,
                                  bool is3D,
                                  bool nativeDV,
                                  bool progressive,
                                  KODI::WINDOWING::WholeMultipleVideo video,
                                  RESOLUTION& gui,
                                  bool automatic,
                                  RESOLUTION sized)
  {
    return false;
  }
  //! \brief Hades: the pixel clock of the mode of a resolution, in kHz; 0 where it is not known
  //! ("Adjust display resolution", windowing/VideoSizeMode.h). Any thread.
  virtual int64_t ResolutionClockKHz(RESOLUTION res) const { return 0; }
  //! \brief Hades: "Try 48 Hz on this display" (windowing/Mode48Trial.h): the resolution of the
  //! 48 Hz mode (with ntsc, 47.952 Hz) made of the display's own mode of base, a 24 or 60 Hz mode of
  //! CTA-861, with what it is made of in strDoubledFrom and no strId; false where none can be
  //! made (by default). Any thread.
  virtual bool DoubledMode(RESOLUTION base, bool ntsc, RESOLUTION_INFO& made) const
  {
    return false;
  }
  //! \brief Hades: whether a 3D video in a resolution goes out in a mode in which the display is told
  //! of its 3D, and switches to it by itself, drawn side by side or one above the other
  //! (STEREO::Told()); false: its halves go out as they are, and it is switched by hand. Any thread.
  virtual bool StereoIsTold(RESOLUTION res) const { return false; }
  //! \brief Hades: what became of the mode made last that was set (MODE48::OUTCOME_*): not known
  //! yet, on the output, or refused by the driver. Any thread.
  virtual int DoubledModeOutcome() const { return 0; }
  //! \brief Hades: what the output and the display allow of a mode for a video: the display's VRR
  //! range and the driver's rules for it, and the floor and ceiling of the pixel clock that its link
  //! puts (VIDEO_SIZE::VrrLink: nothing known by default). Any thread.
  virtual KODI::WINDOWING::VIDEO_SIZE::VrrLink VideoModeLink() const { return {}; }
  //! \brief Hades: ... and its end (CGraphicContext::SetFullScreenVideo())
  virtual void EndVideoAtOwnRate() {}
  //! \brief Hades: a video that does not go at its own rate, without asking (the display has modes of
  //! its size and none with VRR: VIDEO_SIZE::VrrPlace::NONE): what an earlier one wanted goes. Any
  //! thread.
  virtual void ForgetVideoAtOwnRate() {}
  //! \brief Hades: the mode of the menus for the display in use, from the mode of the settings
  //! (videoscreen.screenmode): the one this display had (windowing/gbm/DisplayModeMemory.h); as it
  //! is where the window system keeps none (CDisplaySettings::GetDisplayResolution())
  virtual std::string ScreenModeFor(const std::string& setting) { return setting; }
  //! \brief Hades: the mode of the settings was set while the display in use shows Kodi
  virtual void ScreenModeChosen(const std::string& mode) {}
  //! \brief Hades: a video that waits for a display slow to show its picture (videoscreen.hadesdisplaywait) starts now.
  //! From the application thread.
  //! \return false where none waits
  virtual bool EndDisplayWait() { return false; }
  //! \brief Hades: the refresh rate of a video at its own rate while it goes out, 0 otherwise
  //! (CGraphicContext::GetFPS()). Any thread.
  virtual float VideoRefreshOverride() const { return 0.0f; }
  //! Hades: HDR at more than 8 bits where the graphics send RGB at 8 bits at most can be chosen
  virtual bool SupportsHDRMoreBits() const { return false; }
  //! Hades: ... and RGB at 12 bits first, where the driver has it (NVIDIA driver 620)
  virtual bool SupportsHDRDeepColour() const { return false; }
  //! Hades: "underscanned" in the AVI InfoFrame of every picture can be asked of the driver
  //! (nvidia-modeset.hades_avi_underscan)
  virtual bool SupportsAviUnderscan() const { return false; }
  //! \brief Hades: the display asks for the older Dolby Vision signalling, the HDMI 1.4b vendor
  //! InfoFrame, which native output sends only where the user turns it on: the setting for it is
  //! shown.
  virtual bool SupportsDVHdmi14bChoice() const { return false; }
  //! \brief Hades: the output is a DisplayPort connector that can carry Dolby Vision through the
  //! converter of its board (DVBRIDGE_DV_CONVERTER): the setting for it is shown.
  virtual bool SupportsDVConverterChoice() const { return false; }
  //! \brief Hades: the display has a Dolby Vision block of a version that is not known, and the
  //! output can send Dolby Vision Standard to it all the same: the setting that tries it is shown.
  virtual bool SupportsDVTryDisplayChoice() const { return false; }
  //! \brief Hades: the test of Dolby Vision through the converter behind the output (a setting
  //! action, on the thread of the GUI): nothing where the window system has no such output.
  virtual void TestDVConverter() {}
  //! \brief Hades: a setting that is tried with the display in use when it is turned on (\p setting:
  //! videoscreen.hadesdv1080, videoscreen.hadeshdr10plusdp, videoscreen.hadesdvtrydisplay) was
  //! turned on or off, by the user or by a reset (on the thread of the change).
  virtual void TriedSettingChanged(const std::string& setting, bool on) {}
  //! \brief Hades: the connector of the output names, in HADES_BOOT_OPTION, the kernel option
  //! of the boot menus that the setting \p setting changes (windowing/gbm/drm/BootOption.h): the
  //! setting is shown.
  virtual bool OffersBootOption(std::string_view setting) const { return false; }
  //! \brief Hades: the display takes Dolby Vision Standard and the GUI is at 3840x2160: the setting of
  //! Dolby Vision for the menus is shown.
  virtual bool SupportsDVMenusChoice() const { return false; }
  //! \brief Hades: the display declares Dolby Vision at all (any of its signallings): the settings
  //! that are about what is sent to such a display are shown; a display that does not have it
  //! never sees them.
  virtual bool SupportsDVDisplay() const { return false; }
  //! \brief Hades: the driver of the output takes native Dolby Vision in the timing of this mode
  //! (one of the size and refresh rate of its transport); true where it does not ask for one.
  virtual bool TakesDVTiming(const RESOLUTION_INFO& res) const { return true; }
  /*!
   * \brief Whether the picture that is presented is somewhere else than in the window framebuffer
   *
   * With native Dolby Vision output the window framebuffer holds the transport: the picture
   * packed for the HDMI link, which is no picture to look at. The picture itself, the video and
   * the GUI over it, is then in a framebuffer of its own: floating-point components, full
   * range, BT.2020 primaries and the PQ transfer, of the size of the output, its first row the
   * top one. (Hades: HDR over the tunnel of an HLG video has it in HLG, the transfer that
   * GetEotf() says then.)
   */
  virtual bool HasCaptureFramebuffer() const { return false; }
  /*!
   * \brief Hades: the HDR static metadata of the picture on the output, for a capture of it that
   * is mapped to SDR: the mastering display and the light levels of the picture that the output
   * shows (the video's own, or those of the picture made for the output from it), written into
   * the hasDisplayMetadata, displayMetadata, hasLightMetadata and lightMetadata of the result
   * \return false, and the result left as it is, where they are not known
   */
  virtual bool FillCaptureHdrMetadata(KODI::RENDERING::CAPTURE::CaptureResult& result)
  {
    return false;
  }
  /*!
   * \brief That framebuffer, as it is for the frame that is being drawn
   * \param[out] width its size
   * \param[out] height its size
   * \return its name, or 0 when this frame has no such picture: a capture of it fails
   */
  virtual unsigned int GetCaptureFramebuffer(int& width, int& height) { return 0; }
  virtual bool MoveWindow(int topLeft, int topRight){return false;}
  virtual void FinishModeChange(RESOLUTION res){}
  virtual void FinishWindowResize(int newWidth, int newHeight) {ResizeWindow(newWidth, newHeight, -1, -1);}
  virtual bool CenterWindow(){return false;}
  virtual bool IsCreated(){ return m_bWindowCreated; }
  virtual void NotifyAppFocusChange(bool bGaining) {}
  virtual void NotifyAppActiveChange(bool bActivated) {}
  //! Hades: the system woke from a suspend (CPowerManager::OnWake(), before the other resume
  //! jobs): an output that the driver left off is set again (CWinSystemGbm)
  virtual void OnSystemWake() {}
  virtual void ShowOSMouse(bool show) {}
  virtual bool HasCursor(){ return true; }
  //some platforms have api for gesture inertial scrolling - default to false and use the InertialScrollingHandler
  virtual bool HasInertialGestures(){ return false; }
  //does the output expect limited color range (ie 16-235)
  virtual bool UseLimitedColor();
  //the number of presentation buffers
  virtual int NoOfBuffers();

  /*!
   * \brief Forces the window to fullscreen provided the window resolution
   * \param resInfo - the resolution info
   */
  virtual void ForceFullScreen(const RESOLUTION_INFO& resInfo) {}

  /*!
   * \brief Get average display latency
   *
   * The latency should be measured as the time between finishing the rendering
   * of a frame, i.e. calling PresentRender, and the rendered content becoming
   * visible on the screen.
   *
   * \return average display latency in seconds, or negative value if unknown
   */
  virtual float GetDisplayLatency() { return -1.0f; }

  /*!
   * \brief Get time that should be subtracted from the display latency for this frame
   * in milliseconds
   *
   * Contrary to \ref GetDisplayLatency, this value is calculated ad-hoc
   * for the frame currently being rendered and not a value that is calculated/
   * averaged from past frames and their presentation times
   */
  virtual float GetFrameLatencyAdjustment() { return 0.0; }

  /*!
   * \brief Prefer the shortest time to the screen over render throughput
   *
   * Set while a game is shown full screen, where the delay between a press and
   * its picture is felt. A window system that queues frames ahead of the
   * display stops doing so while this is set.
   */
  void SetLowLatencyPresentation(bool lowLatency) { m_lowLatencyPresentation = lowLatency; }

  virtual bool Minimize() { return false; }
  virtual bool Restore() { return false; }
  virtual bool Hide() { return false; }
  virtual bool Show(bool raise = true) { return false; }

  // videosync
  virtual std::unique_ptr<CVideoSync> GetVideoSync(CVideoReferenceClock* clock) { return nullptr; }

  // notifications
  virtual void OnMove(int x, int y) {}

  /*!
   * \brief Get the screen ID provided the screen name
   *
   * \param screen the name of the screen as presented on the application display settings
   * \return the screen index as known by the windowing system implementation (or the default screen by default)
   */
  virtual unsigned int GetScreenId(const std::string& screen) { return 0; }

  /*!
   * \brief Window was requested to move to the given screen
   *
   * \param screenIdx the screen index as known by the windowing system implementation
   */
  virtual void MoveToScreen(unsigned int screenIdx) {}

  /*!
   * \brief Used to signal the windowing system about the change of the current screen
   *
   * \param screenIdx the screen index as known by the windowing system implementation
   */
  virtual void OnChangeScreen(unsigned int screenIdx) {}

  /*!
   * \brief Hades: what a change of the Monitor setting does (CDisplaySettings::OnSettingChanging())
   */
  enum class ScreenChange
  {
    AS_ALWAYS, //!< as in Kodi: MoveToScreen(), the resolutions, and the question to keep it
    MOVED, //!< the window system shows Kodi on that monitor now: the question to keep it follows
    DONE, //!< nothing more is to be done: the setting takes the monitor (used, or as it is told)
    REFUSED, //!< the setting keeps the monitor it had (the window system told the user why)
  };

  /*!
   * \brief Hades: a window system that changes the monitor by itself does it here
   * \param screen the monitor that the setting names now (a name of GetConnectedOutputs())
   * \param reverting the setting goes back to the monitor it had: a change that was not kept is
   *        undone (nothing is asked then)
   */
  virtual ScreenChange ChangeScreen(const std::string& screen, bool reverting)
  {
    return ScreenChange::AS_ALWAYS;
  }
  /*!
   * \brief Hades: the picture goes to the next display connected to the graphics card, with what
   *        plays (ACTION_SWITCH_DISPLAY; on the thread that draws)
   */
  virtual void SwitchDisplay() {}
  //! Hades: the entry of the power menu for it, which names that display; empty where there is none
  virtual std::string SwitchDisplayLabel() { return {}; }
  /*!
   * \brief Hades: the signal is sent to the display again, with what plays: the output off for a
   *        moment and on again (ACTION_RESEND_SIGNAL; on the thread that draws)
   */
  virtual void ResendSignal() {}

  // OS System screensaver
  /*!
   * \brief Get OS screen saver inhibit implementation if available
   *
   * \return OS screen saver implementation that can be used with this windowing system
   *         or nullptr if unsupported.
   *         Lifetime of the returned object will usually end with \ref DestroyWindowSystem, so
   *         do not use any more after calling that.
   */
  KODI::WINDOWING::COSScreenSaverManager* GetOSScreenSaver();

  // resolution interfaces
  unsigned int GetWidth() { return m_nWidth; }
  unsigned int GetHeight() { return m_nHeight; }
  virtual bool CanDoWindowed() { return true; }
  bool IsFullScreen() { return m_bFullScreen; }

  /*!
   * \brief Check if the windowing system supports moving windows across screens
   *
   * \return true if the windowing system supports moving windows across screens, false otherwise
   */
  virtual bool SupportsScreenMove() { return true; }

  virtual void UpdateResolutions();
  void SetWindowResolution(int width, int height);
  std::vector<RESOLUTION_WHR> ScreenResolutions(float refreshrate);
  std::vector<REFRESHRATE> RefreshRates(int width, int height, uint32_t dwFlags);
  REFRESHRATE DefaultRefreshRate(const std::vector<REFRESHRATE>& rates);
  virtual bool HasCalibration(const RESOLUTION_INFO& resInfo) { return true; }

  /*!
   * \brief Hades: the 3D output of a resolution, for as long as Kodi draws the two eyes of a
   *        stereoscopic picture one above the other or side by side
   *
   * A display that takes 3D over HDMI knows the layout of what it is given from the mode it is
   * given in. Such a mode is not a resolution of the list: it is how one of them is sent while
   * the eyes are drawn that way. CGraphicContext asks when it sets a resolution, sets what it
   * is told here instead, and draws by it (CGraphicContext::GetResInfo() without a
   * resolution); the resolution that Kodi chose, and everything that chooses resolutions,
   * stay as they are.
   *
   * \param res the resolution that is being set
   * \param mode how the eyes are drawn: SPLIT_HORIZONTAL or SPLIT_VERTICAL
   * \param[out] info the mode to set and to draw in: the whole frame, both eyes, with
   *             iBlanking lines or columns between them and the layout in dwFlags
   * \return whether there is one; without one the resolution is set as it always was
   */
  virtual bool GetStereoOutputMode(RESOLUTION res, RenderStereoMode mode, RESOLUTION_INFO& info)
  {
    return false;
  }

  /*!
   * \brief Hades: how to draw the two eyes of a 3D mode that is applied
   * \param wanted the layout to draw (the automatic mode resolved already)
   * \param automatic it comes from the automatic mode ("Same as movie"): the layout of the video
   * \return SPLIT_HORIZONTAL for side by side of the automatic mode where the output takes the
   *         eyes one above the other in a layout that keeps all of each eye (frame packing),
   *         which nothing drawn side by side can be sent as; else what was asked for: a layout
   *         that the user chose is drawn as chosen (STEREO_OUTPUT::MayDrawForFramePacking())
   */
  virtual RenderStereoMode GetStereoOutputArrangement(RenderStereoMode wanted, bool automatic)
  {
    return wanted;
  }

  /*!
   * \brief Hades: the driver refused frame packing for the 3D output of this video
   *        (CStereoscopicsManager: said next to the automatic mode in the list of 3D modes)
   */
  virtual bool StereoFramePackingRefused() const { return false; }

  /*!
   * \brief Hades: what the driver refused for the 3D output of this video is tried again
   *        (STEREO_OUTPUT::ChoiceRetriesRefused(): a 3D mode chosen by the user)
   * \return something had been refused, and is tried again when the resolution is set next
   */
  virtual bool RetryRefusedStereoOutput() { return false; }

  /*!
   * \brief Hades: side by side with each eye whole (RenderStereoMode::SPLIT_VERTICAL_FULL) is offered:
   *        the window system can set a mode twice as wide as a picture for it (GetStereoOutputMode())
   */
  virtual bool OffersStereoWholeEyes() const { return false; }

  /*!
   * \brief Hades: whether side by side is to go out with each eye whole, in a mode twice as wide as a
   *        picture at the refresh rate of the resolution, where the display has one; else as side by
   *        side (GetStereoOutputMode()). Set before the mode is applied, and by any change of the
   *        3D mode made elsewhere (not asked: false).
   * \return whether side by side goes out with each eye whole for the resolution of the video now:
   *         its frame is that wide already (asked for or not), or it is asked for and the display has
   *         such a mode at its refresh rate
   */
  virtual bool SetStereoWholeEyes(bool asked) { return false; }

  /*!
   * \brief Hades: a change of the way the eyes are drawn, for which the resolution is set again
   *        (CGraphicContext::Flip()), applied where the output stays as it is
   * \param res what the resolution is set to (its 3D output, where it has one)
   * \return whether it was applied in place: the output is in what res asks for already, and nothing
   *         about it needs a change of mode, so the display is not set again and no one is told of
   *         a change. False: res is set as any other (SetFullScreen())
   */
  virtual bool SetStereoModeInPlace(RESOLUTION_INFO& res) { return false; }

  /*!
   * \brief Hades: whether the display says that it takes stereoscopic 3D
   *
   * What it said when Kodi started on it, as with what it says of HDR; where the window system
   * looks at a display again later (GBM: at one with Dolby Vision, when a video starts), what
   * it said then. Asked, from any thread, by what decides when a video is opened whether the
   * second view of a video of two views is decoded (KODI::MULTIVIEW::Allowed()).
   */
  virtual bool HasStereoDisplay() { return false; }

  /*!
   * \brief Hades: whether the display shows two pictures side by side by itself, one to each eye
   *        (KODI::GUILIB::STEREO_OUTPUT::ShowsTwoPictures(): AR glasses switched to 3D), from the
   *        modes that the resolutions were last made of. Asked from any thread, as HasStereoDisplay().
   */
  virtual bool ShowsTwoPictures() { return false; }

  // text input interface
  virtual std::string GetClipboardText(void);

  // Display event callback
  virtual void Register(IDispResource *resource) = 0;
  virtual void Unregister(IDispResource *resource) = 0;

  // render loop
  void RegisterRenderLoop(IRenderLoop *client);
  void UnregisterRenderLoop(IRenderLoop *client);
  void DriveRenderLoop();

  // winsystem events
  virtual bool MessagePump() { return false; }

  // Access render system interface
  virtual CGraphicContext& GetGfxContext() const;

  /*!
   * \brief Get OS specific hardware context
   *
   * \return OS specific context or nullptr if OS not have
   *
   * \note This function is currently only related to Windows with DirectX,
   * all other OS where use GL returns nullptr.
   * Returned Windows class pointer is ID3D11DeviceContext1.
   */
  virtual void* GetHWContext() { return nullptr; }

  std::shared_ptr<CDPMSSupport> GetDPMSManager();

  /*!
   * \brief Signal the role of the output surface: video playback or idle GUI.
   *
   * Called by video renderers at Configure (with videoPicture) and at UnInit
   * (nullptr). On platforms with a flip-flop plane-role model (single-plane
   * GBM), implementations adopt the output plane as the video plane while
   * a video is playing and revert it to the gui plane on disable. Returns
   * true if the role transition was applied.
   */
  virtual bool SetVideoOutput(const VideoPicture* videoPicture) { return false; }

  /*!
   * \brief Set colorimetry (BT.709, BT.2020, etc). Passing nullptr as the
   * parameter resets to "Default" (display then decides based on rez)
   *
   */
  virtual void SetColorimetry(const VideoPicture* videoPicture) {}

  /*!
   * \brief Set the HDR metadata. Passing nullptr as the parameter should
   * disable HDR.
   *
   */
  virtual bool SetHDR(const VideoPicture* videoPicture) { return false; }
  //! Hades: the metadata of the picture just drawn, where its HDR passes through.
  virtual void SetHDRFrame(const KODI::WINDOWING::HDRFrame& frame) { SetHDR10Plus(frame.plus); }
  //! Hades: SetHDRFrame() gives the display the static metadata of each picture, its mastering
  //! display among them: another one needs no other renderer.
  virtual bool SupportsLiveHDRMetadata() const { return false; }
  //! Hades: whether the output kept another mastering display than that of the picture shown, which
  //! the driver refused: it is to be set up again, also for the picture that it was set up with.
  //! Told once.
  virtual bool TakeHDRMetadataKept() { return false; }
  //! Hades: the payload of the HDR10+ vendor-specific InfoFrame of the picture of the frame that
  //! is drawn now (VideoPicture::hdr10PlusVsif), nothing for one without. Called for each frame
  //! of a video whose HDR SetHDR() passes through; a window system that can send it does, with
  //! that frame.
  virtual void SetHDR10Plus(const std::optional<std::array<uint8_t, 27>>& payload) {}
  // UWP refreshes cached HDR state on the UI thread when this is queried.
  virtual bool IsHDRDisplay() { return false; }
  virtual HDR_STATUS ToggleHDR() { return HDR_STATUS::HDR_UNSUPPORTED; }
  virtual HDR_STATUS GetOSHDRStatus() { return HDR_STATUS::HDR_UNSUPPORTED; }
  virtual CHDRCapabilities GetDisplayHDRCapabilities() const { return {}; }
  virtual KODI::UTILS::Eotf GetEotf() const { return KODI::UTILS::Eotf::TRADITIONAL_SDR; }
  virtual KODI::UTILS::Colorimetry GetColorimetry() const
  {
    return KODI::UTILS::Colorimetry::DEFAULT;
  }
  static const char* SETTING_WINSYSTEM_IS_HDR_DISPLAY;
  virtual float GetGuiSdrPeakLuminance() const { return .0f; }
  virtual bool HasSystemSdrPeakLuminance() { return false; }

  /*!
   * \brief System supports Video Super Resolution HW upscaler i.e.:
   * "NVIDIA RTX Video Super Resolution" or "Intel Video Super Resolution"
   *
   */
  virtual bool SupportsVideoSuperResolution() { return false; }

  // GUI compositing for HDR: render GUI to FBO, composite with tone mapping
  // colorTransfer: AVCOL_TRC_SMPTE2084 (PQ) or AVCOL_TRC_ARIB_STD_B67 (HLG), 0 to disable
  virtual bool SetGuiCompositing(int colorTransfer) { return false; }
  // guiWillRender: hint that GUI rendering is about to fire this frame.
  // When false, implementations should skip FBO bind/clear since no GUI
  // draws will land in the FBO this frame.
  virtual bool BeginGuiComposite(bool guiWillRender) { return false; }
  virtual void EndGuiComposite() {}
  virtual void CompositeGui() {}
  // Hades: the GUI pass of this frame runs and is not composited over the video:
  // BeginGuiComposite() returned false although the pass runs (the FBO of the GUI could not be
  // made or bound, the composite was turned off or could not be set up again), and the window's
  // buffer is what goes to the screen. A video that is drawn under the composited GUI is drawn in
  // the pass then, under the GUI (KODI::RENDERING::VideoInGuiPass()): after it, it would cover it.
  virtual bool GuiPassUncomposited() const { return false; }
  // Hades: the video that RenderEx() draws under the composited GUI goes into this window's
  // buffer, and so into each eye of a 3D output, as the GUI pass is drawn (CApplication::Render());
  // not where it goes into an output of its own (native Dolby Vision draws it into its frame once
  // a frame)
  virtual bool VideoLayerInEachEye() const { return true; }

  // True when GUI is rendered to an FBO that is then color-transformed
  // (sRGB -> PQ/HLG) and composited against HDR video in that non-linear
  // space. Alpha blending assumes linear light; blending non-linear values
  // yields wrong transparency. The composite shader compensates by squaring
  // the GUI coverage (see gles_gui_composite.frag).
  virtual bool IsHdrComposite() const { return false; }
  // Hades: the GUI is rendered to an FBO and composited over the video by the window system, into
  // HDR (IsHdrComposite()) or into SDR of BT.2020 primaries (SetSdrWide()): the GUI draws its
  // coverage into the alpha of the FBO, in full range (the composite encodes the range)
  virtual bool IsGuiComposite() const { return IsHdrComposite(); }
  // Hades: an SDR video of BT.2020 primaries goes out in BT.2020 as it is, the display told so and
  // the GUI composited over it in BT.2020 (KODI::UTILS::SDRWIDE). With a picture: sets that up and
  // returns an empty string, or changes nothing and returns why not. With none: ends it.
  // Hades: ... or an HDR picture mapped to SDR (mapped), sent in the container that
  // videoscreen.hadessdrhdrgamut asks for (container: 1 BT.2020, 2 DCI-P3 (D65), as
  // KODI::UTILS::SDRWIDE::Container; an SDR video of BT.2020 is always 1)
  virtual std::string SetSdrWide(const VideoPicture* picture,
                                 int container = 1,
                                 bool mapped = false)
  {
    (void)container;
    (void)mapped;
    return picture ? "the window system cannot send it" : std::string();
  }
  // Hades: the container an HDR picture mapped to SDR would go out in now (asked before the picture is mapped:
  // the bridge maps into it): 1 BT.2020, 2 DCI-P3 (D65), or 0, BT.709 as Kodi, with *why where the setting asks for
  // a wider one that the display, the driver or the output does not take
  // (Hades: stereo, for a picture of a 3D video, whose gamut the choice for 3D video may set:
  // KODI::UTILS::STEREO3D::Container())
  virtual int SdrMappedContainer(std::string* why, bool stereo = false) const
  {
    (void)why;
    (void)stereo;
    return 0;
  }
  // Hades: ... and the container an SDR video would go out in now (videoscreen.hadessdrgamut): 1 BT.2020, or 0, BT.709
  // as Kodi, with *why where the setting asks for BT.2020 and the display, the driver or the output does not take it
  virtual int SdrVideoContainer(std::string* why) const
  {
    (void)why;
    return 0;
  }
  // Hades: whether a Dolby Vision 3D film whose base layer is no picture by itself (profile 20 with
  // compatibility 0) can be rebuilt in 3D here, a view at a time by the bridge (KODI::UTILS::STEREO3D):
  // both of its views are decoded then; else its base view alone, in 2D (KODI::MULTIVIEW::KeptToOneView())
  virtual bool RebuildsDolbyVisionIn3D() const { return false; }
  // Hades: ... and whether it is set up (the composite into SDR of BT.2020 is on)
  virtual bool IsSdrWide() const { return false; }

  // Hades: native Dolby Vision output draws the video in RenderEx() and puts the GUI over it from
  // its FBO (CompositeGui()), so the FBO of the frame before is what drawing the GUI again would
  // give wherever no control marked itself dirty: then the video window and its control need not
  // dirty themselves in every frame, and the GUI pass may be left out (CApplication::FrameMove()).
  // Pure: asked more than once in a frame.
  virtual bool GuiPassReusable() const { return false; }
  // Hades: the GUI pass of this frame is left out and the composite reads the FBO of the frame
  // before
  virtual bool GuiPassSkipped() const { return false; }
  // Hades: a frame goes to the screen: its GUI pass drew, or was left out (GuiPassSkipped()); for
  // the frame counter of the GUI (System.FPS)
  virtual bool FrameShown(bool rendered) const { return rendered; }
  // Hades: a playback has begun, its first picture or sound is out (GUI_MSG_PLAYBACK_AVSTARTED,
  // on the thread of the interface): also the next video of a playlist, which the player opens
  // without stopping
  virtual void PlaybackAVStarted() {}
  // Hades: the player information opens (its window is being set up, before its first frame): what it shows
  // is published now, so that its first frame has the values in it
  virtual void PlayerInfoOpens() {}

  /*!
   * \brief Gets debug info from video renderer for use in "Debug Info OSD" (Alt + O)
   *
   */
  virtual DEBUG_INFO_RENDER GetDebugInfo() { return {}; }

  virtual std::vector<std::string> GetConnectedOutputs() { return {}; }

  /*!
   * \brief Hades: an output as the Monitor setting offers it
   */
  struct OutputOption
  {
    std::string value; //!< what the setting keeps: a name of GetConnectedOutputs()
    std::string label; //!< what is shown for it
  };

  /*!
   * \brief Hades: the outputs of GetConnectedOutputs(), in its order, each with what the Monitor
   *        setting shows it by; by default its name
   */
  virtual std::vector<OutputOption> GetConnectedOutputOptions()
  {
    std::vector<OutputOption> options;
    for (const std::string& output : GetConnectedOutputs())
      options.push_back({output, output});
    return options;
  }

  /*!
   * \brief Hades: what the Monitor setting shows for the output that it names when that output
   *        is not among GetConnectedOutputs(); by default its name
   */
  virtual std::string GetMissingOutputLabel(const std::string& output) { return output; }

  /*!
    * \brief Returns the number of physical monitors/outputs.
    *
    * Every backend's GetConnectedOutputs() includes OUTPUT_NAME_DEFAULT as
    * the first entry; this is a placeholder (not a physical display) that
    * means "let the system choose". This method excludes that placeholder
    * from the count.
    *
    * \return Number of physical monitors/outputs.
    */
  virtual size_t GetPhysicalOutputCount()
  {
    const auto outputs = GetConnectedOutputs();
    return (!outputs.empty() && outputs[0] == OUTPUT_NAME_DEFAULT) ? outputs.size() - 1
                                                                   : outputs.size();
  }

  /*!
   * \brief Return true when HDR display is available and enabled in settings
   *
   */
  bool IsHDRDisplaySettingEnabled();

  /*!
   * \brief Return true when "Video Super Resolution" is supported and enabled in settings
   *
   */
  bool IsVideoSuperResolutionSettingEnabled();

  /*!
   * \brief Return true when setting "High Precision Processing" is enabled
   *
   */
  bool IsHighPrecisionProcessingSettingEnabled();

  /*!
   * \brief Get dither settings
   *
   * \return std::pair containing dither enabled (bool) and dither depth (int)
   */
  std::pair<bool, int> GetDitherSettings();

  /*!
   * \brief Binds a shared context to the current thread, in order to upload textures asynchronously.
   * \return Return true if a texture upload context exists and the binding succeeds.
   */
  virtual bool BindTextureUploadContext() { return false; }

  /*!
   * \brief Unbinds the shared context.
   * \return Return true if the texture upload context has been unbound.
   */
  virtual bool UnbindTextureUploadContext() { return false; }

  /*!
   * \brief Checks if a graphics context is already bound to the current thread.
   * \return Return true if so.
   */
  virtual bool HasContext() { return false; }

protected:
  void UpdateDesktopResolution(RESOLUTION_INFO& newRes, const std::string &output, int width, int height, float refreshRate, uint32_t dwFlags);
  void UpdateDesktopResolution(RESOLUTION_INFO& newRes,
                               const std::string& output,
                               int width,
                               int height,
                               int screenWidth,
                               int screenHeight,
                               float refreshRate,
                               uint32_t dwFlags);
  virtual std::unique_ptr<KODI::WINDOWING::IOSScreenSaver> GetOSScreenSaverImpl() { return nullptr; }

  int m_nWidth = 0;
  int m_nHeight = 0;
  int m_nTop = 0;
  int m_nLeft = 0;
  bool m_bWindowCreated = false;
  bool m_bFullScreen = false;
  bool m_bBlankOtherDisplay = false;
  float m_fRefreshRate = 0.0f;
  std::unique_ptr<KODI::WINDOWING::COSScreenSaverManager> m_screenSaverManager;
  CCriticalSection m_renderLoopSection;
  std::vector<IRenderLoop*> m_renderLoopClients;

  std::unique_ptr<IWinEvents> m_winEvents;
  std::unique_ptr<CGraphicContext> m_gfxContext;
  std::shared_ptr<CDPMSSupport> m_dpms;
  std::atomic<bool> m_lowLatencyPresentation{false};
};
