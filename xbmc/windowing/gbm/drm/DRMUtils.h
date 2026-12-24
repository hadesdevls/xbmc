/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DRMConnector.h"
#include "DRMCrtc.h"
#include "DRMEncoder.h"
#include "DRMFramebuffer.h"
#include "DRMOutputChoice.h"
#include "DRMPlane.h"
#include "DRMSoundOutputs.h"
#include "DRMStereo.h"
#include "FloatRefusal.h"
#include "windowing/Resolution.h"
#include "windowing/gbm/GBMUtils.h"

#include <atomic>
#include <chrono>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <gbm.h>
#include <xf86drm.h>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

constexpr const char* SETTING_VIDEOSCREEN_LIMITGUISIZE = "videoscreen.limitguisize";
constexpr const char* SETTING_VIDEOSCREEN_COLORRANGE = "videoscreen.colorrange";

// https://github.com/torvalds/linux/blob/7d0a66e4bb9081d75c82ec4957c50034cb0ea449/drivers/
// gpu/drm/amd/display/amdgpu_dm/amdgpu_dm_crtc.c#L683-L692
//
// amdgpu drm driver needs at least 1 primary plane to active when doing a modeset
inline constexpr int QUIRK_NEEDSPRIMARY = 1 << 0;

struct outputformat
{
  uint32_t drm;
  uint8_t bpp;
  uint8_t alpha;
  bool active;
  std::vector<uint64_t> modifiers;
};

class CDRMUtils
{
public:
  CDRMUtils() = default;
  virtual ~CDRMUtils();
  virtual void FlipPage(struct gbm_bo* bo, bool rendered, bool videoLayer, bool async) {}
  virtual bool SetVideoMode(const RESOLUTION_INFO& res, struct gbm_bo* bo) { return false; }
  virtual bool SetActive(bool active) { return false; }
  virtual bool InitDrm();
  virtual void DestroyDrm();
  virtual bool SupportsFencing() { return false; }
  //! \brief Whether the driver takes this buffer on the output plane, asked without showing it.
  //! An output that cannot ask says no.
  virtual bool TestFramebuffer(struct gbm_bo* bo) { return false; }
  //! Hades: Kodi's own buffers of more than 8 bits (COwnScanout) hold a frame upside down for the
  //! display, as OpenGL draws into a framebuffer object (its first row is the bottom one of the
  //! picture): the plane that scans them out reflects them from top to bottom (rotation,
  //! reflect-y). Once that has been asked, every frame says the rotation of its plane, so that the
  //! window of EGL goes out upright after them.
  void SetReflectY(bool on)
  {
    m_reflectY = on;
    m_reflectSaid = m_reflectSaid || on;
  }
  //! Hades: whether a plane can reflect what it scans out from top to bottom (SetReflectY())
  static bool CanReflectY(CDRMPlane* plane);
  //! \brief Whether the driver refused a commit of the ordinary output since this was last
  //! asked: it then showed the buffer with the state of the commit before, or nothing at all.
  //! Not told: a commit made while the output is meant to be off, which shows nothing, and the
  //! one that also turns off the outputs Kodi does not use.
  virtual bool TakeFlipRefused() { return false; }
  //! \brief Whether the driver did not take a commit of the ordinary output since this was last
  //! asked, for whatever reason: also the ones that TakeFlipRefused() does not tell of, but for
  //! a commit made while the output is meant to be off. What such a commit carried is lost.
  virtual bool TakeFlipDropped() { return false; }
  //! \brief Hades: whether the buffer given to the last FlipPage() went out to the output, with its
  //! own request or with the one before it: false where the driver refused the commit, or no
  //! framebuffer could be made of the buffer (CGBMSurface::GiveBackRefused()). True where there was
  //! no buffer, and for an output that cannot tell.
  virtual bool LastBufferTaken() const { return true; }
  //! \brief Hades: a change of mode that the driver kept refusing was given up since this was
  //! asked last (CDRMAtomic, CModesetRetry)
  virtual bool TakeModesetGivenUp() { return false; }
  //! \brief Hades: what the last refusal that TakeFlipRefused() told of was about, as the driver
  //! answers when it is asked again with bo, an 8-bit buffer of the output, in place of the
  //! frame's (JudgeFloatRefusal()). Asked once for each refusal; UNKNOWN when it cannot be asked
  //! (the refusal was not of a test, or this output cannot ask).
  virtual FloatRefusal RefusedForBuffer(struct gbm_bo* bo) { return FloatRefusal::UNKNOWN; }
  //! \brief The next commit may be a modeset. Whether the output is on stays as it is:
  //! SetActive() allows a modeset too, and turns the output on or off.
  virtual void AllowModeset() {}

  int GetFileDescriptor() const { return m_fd; }
  int GetRenderNodeFileDescriptor() const { return m_renderFd; }
  const char* GetRenderDevicePath() const { return m_renderDevicePath; }
  CDRMPlane* GetVideoPlane() const { return m_video_plane; }
  CDRMPlane* GetGuiPlane() const { return m_gui_plane; }
  CDRMCrtc* GetCrtc() const { return m_crtc; }
  CDRMConnector* GetConnector() const { return m_connector; }
  /*!
   * \brief Hades: after a hot-plug event of this device, its outputs other than Kodi's own read
   *        again, each with a probe by Kodi, which is the DRM master (issue #43)
   *
   * The probe is what the DRM uAPI asks of the master after such an event: amdgpu reads the display
   * at the hot-plug interrupt, but the status that it reports of the connector without a probe
   * (drmModeGetConnectorCurrent(), and any handle that is not the master's) is the one of the last
   * probe. An output whose display came, went or changed is decided again for the sound in use
   * (KEEP_OUTPUTS::DecideSoundAgain()). On the thread that draws only.
   * \return an output changed (KEEP_OUTPUTS::OutputsChangedSince())
   */
  bool RefreshOtherOutputs();
  const drmModeModeInfo* GetSelectedMode() const { return m_mode; }
  //! Hades: the size of the resolution that was selected with the mode (SetMode()): what a commit
  //! takes of its buffer on the plane (SRC_W, SRC_H)
  int GetResolutionWidth() const { return m_width; }
  int GetResolutionHeight() const { return m_height; }
  //! Hades: select again a mode of the connector that GetSelectedMode() gave, of the size of the
  //! one selected now (after a SetMode() whose change of mode did not happen)
  void ReselectMode(const drmModeModeInfo* mode);
  /*!
   * \brief Hades: the resolution of the 48 Hz mode (with ntsc, 47.952 Hz) made of the mode at a
   *        place of the connector, a 24 or 60 Hz mode of CTA-861 ("Try 48 Hz on this display",
   *        windowing/Mode48.h): its strDoubledFrom says what SetMode() makes it of again, and it
   *        has no strId. False where the mode at that place makes none. Any thread.
   */
  bool DoubledModeInfo(int place, bool ntsc, RESOLUTION_INFO& info);
  //! Hades: ... the mode itself of such a resolution, made again of the mode of the connector that it
  //! was made of; false where that is no longer at its place. On the thread that sets modes.
  bool DoubledModeOf(const RESOLUTION_INFO& res, drmModeModeInfo& made) const;
  //! Hades: what became of the 48 Hz mode that SetMode() selected last (MODE48::OUTCOME_*).
  //! Any thread.
  int DoubledModeOutcome() const { return m_doubledOutcome.load(std::memory_order_acquire); }
  //! Hades: the modes of the connector in use as Kodi read them: its resolutions are made of them
  //! (GetModes(), the place of a mode among them is the strId of its resolution)
  std::vector<drmModeModeInfo> GetConnectorModes() const;
  /*!
   * \brief Hades: what Kodi knows of the connector in use (its modes, its EDID, its properties)
   *        becomes what was read of it again, with its display probed
   *        (CWinSystemGbm::RefreshModes())
   * \param probed what drmModeGetConnector() gave, which this takes
   * \param screenPlace the place among its modes of the mode on the screen (the selected one, by
   *        its timing), which is selected there; -1 where it is not one of them: the selected mode
   *        stays what it is (what it points to is kept) until another one is set
   */
  void TakeConnectorModes(drmModeConnector* probed, int screenPlace);
  std::vector<outputformat>& GetOutputFormats() { return m_output_formats; }
  bool FindGuiPlane(uint32_t format, uint64_t modifier);
  bool FindVideoPlane(uint32_t format, uint64_t modifier);
  bool FindVideoAndGuiPlane(uint32_t format, uint64_t modifier, uint64_t width, uint64_t height);
  // FindGuiPlane never releases a D2P video plane reservation; a caller that
  // means "video is over" states it here before revalidating the gui plane.
  void ReleaseVideoPlane() { m_video_plane = nullptr; }
  bool HasQuirk(int quirk) const { return m_drm_quirks & quirk; }
  //! Hades: the name of the driver of the device ("amdgpu", "i915", "nvidia-drm"...), as it was read
  //! when the device was opened; empty where it could not be read. For what is asked with each
  //! picture, without a call to the kernel
  const std::string& DriverName() const { return m_driverName; }

  //! \param now (Hades) the outputs of this device as they are now (OwnOutputs()), not as Kodi
  //!        read them last
  std::vector<std::string> GetConnectedConnectorNames(bool now = false);
  //! Hades: the same outputs, each with what the settings show it by (OfferedOutputs()): the
  //! value of each is its name of GetConnectedConnectorNames()
  std::vector<DRMOutputOption> GetOfferedOutputs(bool now = false);
  //! With several graphics devices: whether the one that is open was chosen among them for its
  //! display (OpenDrm()); and a way to have the first one that has a display taken from then on,
  //! as it was before that choice existed, for when the one that was chosen cannot be started.
  static bool ChosenAmongDevices() { return m_chosenAmongDevices; }
  static void UseFirstDevice()
  {
    m_useFirstDevice = true;
    m_chosenAmongDevices = false;
  }
  /*!
   * \brief Hades: what this start of Kodi chooses its output by, where a monitor that the setting
   *        named is to be kept or not (DRMMonitorConfirm.h): the value of the setting that it uses
   *        in place of the one saved, and the outputs that it leaves out where another one can be
   *        used (displays that were not kept). Set before the device is opened.
   */
  static void SetStartChoice(std::string use, std::vector<std::string> exclude)
  {
    s_startUse = std::move(use);
    s_startExclude = std::move(exclude);
  }
  /*!
   * \brief Hades: where the Monitor setting takes Kodi with this output named in it, against where
   *        it is (MoveFor() of DRMOutputChoice.h: where a start of Kodi would take it)
   * \param now the outputs of this device as they are now (OwnOutputs()); as Kodi last read them
   *        otherwise. Those of the other devices are as they were when this one was chosen: no
   *        device is opened for this.
   * \param[out] devices those outputs, in the order in which the devices are looked at when Kodi
   *        starts, each with what it is shown by (model)
   * \param[out] here which of them are of this device
   */
  DRMMove OutputMoveFor(const std::string& asked,
                        bool now,
                        std::vector<std::vector<DRMOutput>>& devices,
                        int& here);
  /*!
   * \brief Hades: the outputs of this device, in its order
   * \param now as they are now, without a probe (what the kernel knows: connected, driven, the
   *        EDID of the display); else as Kodi read them last
   * \param dolbyVision whether the display of an HDMI output takes Dolby Vision Standard is read
   *        from its EDID too
   */
  std::vector<DRMOutput> OwnOutputs(bool now, bool dolbyVision);
  //! Hades: the output of this device at a place of OwnOutputs(); nullptr where there is none
  CDRMConnector* GetOwnConnector(int index) const
  {
    return index >= 0 && index < static_cast<int>(m_connectors.size())
               ? m_connectors[index].get()
               : nullptr;
  }

  /*!
   * \brief Hades: Kodi moves to another output of this device while it runs
   * (CWinSystemGbm::ChangeScreen()), and what it moves with
   */
  struct OutputMove
  {
    CDRMConnector* connector{nullptr}; //!< the output it moves to
    CDRMEncoder* encoder{nullptr}; //!< an encoder that can drive it from crtc
    CDRMCrtc* crtc{nullptr}; //!< the one in use, where it can drive that output (MoveCrtc())
    //! the plane that shows Kodi there: the one in use, where crtc is the one in use
    CDRMPlane* plane{nullptr};
    int modeIndex{-1}; //!< the mode its display prefers, as a start of Kodi takes it
    drmModeModeInfo mode{}; //!< ... that mode
    int width{0}; //!< the size of the window in that mode
    int height{0};
  };
  /*!
   * \brief Hades: the move to an output of this device, which is read again first (its display
   *        probed: what Kodi knew of it may be of when it started)
   * \param[out] why what stands in the way, for the log, when there is no move to it
   * \return false where the output is the one in use, or has nothing connected to it, no mode,
   *         no CRTC that can drive it or no plane that takes what Kodi shows
   */
  bool PlanOutputMove(CDRMConnector* connector, OutputMove& move, std::string& why);
  /*!
   * \brief Hades: Kodi uses that output from now on. The next commit of a mode makes the move:
   *        the output in use leaves its CRTC, every other output of the device goes off, and it
   *        is not given up for the request before it, which is of the other output (CDRMAtomic).
   *        Its result is told once (TakeMoveResult()).
   */
  void MoveOutput(const OutputMove& move);
  /*!
   * \brief Hades: whether the driver took the commit that made the last move (MoveOutput()):
   *        nothing while that commit has not been made; told once
   */
  std::optional<bool> TakeMoveResult() { return std::exchange(m_moveResult, std::nullopt); }
  //! The output that Kodi shows itself on, as the choice among the outputs looks at it
  //! (DRMOutputChoice.h); one without a name when Kodi shows itself on none
  //! (whether its display takes Dolby Vision is not looked at: the caller knows its display)
  DRMOutput OutputInUse();
  //! The node of the device that is open ("/dev/dri/card1"); empty when none is
  const std::string& GetNode() const { return m_node; }
  //! The outputs of every graphics device as this start saw them, when it chose its own or
  //! found none that it could use: what a later look is compared with. Empty where the start
  //! did not look at every device (no output was looked for, or the first of several devices
  //! that has a display was taken).
  const DRMLook& LookAtStart() const { return m_lookAtStart; }
  //! The outputs of every graphics device as they are now, in the order in which the devices
  //! are looked at when Kodi starts; those of a device that Kodi cannot show itself with are
  //! left out. Each device is opened for the question and closed again (the one in use through
  //! a second handle, which is not its master). An output that is asked reads its display
  //! again, which can take its driver a while: not for the thread that draws, and not while a
  //! video plays, nor while OtherDevicesPending() (CDRMDisplayWatch sees to all three).
  //! Empty when the devices cannot be listed.
  static DRMLook LookAtOutputs();
  //! Whether the displays of the devices that Kodi does not use are still to be turned off
  //! (DisableOtherDevices(), a while after Kodi is up). Turning them off takes being the first
  //! to open each of those devices: nothing else of Kodi opens a device until it is done.
  static bool OtherDevicesPending() { return m_otherDevicesPending.load(); }

  virtual RESOLUTION_INFO GetCurrentMode();
  //! \brief The modes that Kodi chooses from. Not those with a 3D layout: they are the same
  //! timings sent another way, and are set only for what is drawn stereoscopically
  //! (GetStereoModes(), GetModeInfo()).
  virtual std::vector<RESOLUTION_INFO> GetModes();
  virtual bool SetMode(const RESOLUTION_INFO& res);
  //! \brief Every mode of the output with its 3D layout, in the order of the connector: the
  //! index of a mode is the strId of its RESOLUTION_INFO. Empty without an output.
  std::vector<STEREO::Mode> GetStereoModes() const;
  //! \brief Hades: the index of the display's preferred mode (DRM_MODE_TYPE_PREFERRED), of no 3D
  //! layout; -1 where it names none (STEREO::OwnSizeMode())
  int GetPreferredModeIndex() const;
  //! \brief What Kodi is told of the mode at an index of the connector, also of one that
  //! GetModes() leaves out
  //! \return whether there is such a mode
  bool GetModeInfo(int index, RESOLUTION_INFO& info);
  //! \brief The 3D layout of the mode of the connector that a resolution information names
  //! (its strId); none where it names no mode
  STEREO::Layout GetModeLayout(const RESOLUTION_INFO& res) const;
  //! \brief The mode that the output is in now, as the kernel tells it: what the last commit
  //! of a mode left there, whether the driver took that commit or not
  //! \return whether the output has a mode
  bool GetOutputMode(STEREO::Mode& mode) const;
  //! \brief The selected mode (the one that is set, or is being set) as DRMStereo.h takes a
  //! mode; all of it zero without one
  STEREO::Mode GetSelectedStereoMode() const;
  /*!
   * \brief What the driver asks of the buffer that is shown in the selected mode, where that
   *        mode is frame packed and the driver is nvidia-drm
   *
   * nvidia-drm makes the two eyes of a frame-packed frame out of the lines of the one buffer
   * (STEREO::NVKMS_SURFACE_OFFSET_ALIGNMENT in DRMStereo.h tells how), and refuses the commit
   * of a buffer it cannot do that with. Nothing is asked in any other mode or by any other
   * driver.
   *
   * \param format of the buffer
   * \param[in,out] width the width of the mode; made the width to create the buffer with
   * \return whether something is asked: the buffer is then also to be created with
   *         DRM_FORMAT_MOD_LINEAR and nothing else
   */
  bool FramePackedBufferDemands(uint32_t format, int& width) const;
  //! \brief Whether a buffer that was made meets it; true where nothing is asked
  //! \param[out] wrong what does not, for the log
  bool FramePackedBufferUsable(struct gbm_bo* bo, std::string& wrong) const;
  //! \brief Hades: for the log, a buffer that is to hold a frame-packed frame for the driver: its
  //!        size, pitch, modifier and where the second eye begins; empty where nothing is asked
  //!        (FramePackedBufferDemands())
  std::string DescribeFramePackedBuffer(struct gbm_bo* bo) const;
  //! \brief The selected mode is frame packed, and the driver makes the eyes out of the lines of
  //!        the one buffer (nvidia-drm; see FramePackedBufferDemands()). The mode is looked at
  //!        first: no other mode asks the driver for its name.
  bool FramePackedByOffsets() const;
  /*!
   * \brief Hades: whether the driver takes this buffer in the selected frame-packed mode
   *        (FramePackedByOffsets()), asked in a test commit of that mode with what the next
   *        commit carries; nothing changes on the output (issue #33, FramePackedOwn.h)
   * \param[out] why what the driver answered, where it refused it
   * \return nothing where it cannot be asked: another mode or driver, an output that is off,
   *         no atomic modesetting
   */
  virtual std::optional<bool> TestFramePacked(struct gbm_bo* bo, std::string& why)
  {
    return std::nullopt;
  }
  /*!
   * \brief Hades: whether the driver takes this buffer in this frame-packed mode of the connector,
   *        whatever mode is set now and whatever the driver, asked in a test commit that sets it
   *        with the plane covering its whole frame (STEREO::ScanoutHeight()); nothing changes on
   *        the output (the card "3D: frame packing" of Check this setup, FramePackingCheck.h)
   * \return nothing where it cannot be asked, as TestFramePacked()
   */
  virtual std::optional<bool> TestFramePackedMode(const drmModeModeInfo& mode,
                                                  struct gbm_bo* bo,
                                                  std::string& why)
  {
    return std::nullopt;
  }
  //! \brief Hades: the modes of the connector with HDMI 3D frame packing, as the driver lists them
  std::vector<drmModeModeInfo> FramePackedModes() const;

  void SetInFenceFd(int fd) { m_inFenceFd = fd; }
  //! Hades: the out-fence of the last commit, still Kodi's (TakeOutFenceFd() takes it); -1: none
  int OutFenceFd() const { return m_outFenceFd; }
  int TakeOutFenceFd()
  {
    int fd{-1};
    return std::exchange(m_outFenceFd, fd);
  }

protected:
  //! Hades: the rotation of the output plane, as SetReflectY() asks
  uint64_t PlaneRotation() const;
  bool m_reflectY{false}; //!< (Hades) SetReflectY()
  bool m_reflectSaid{false}; //!< (Hades) the frames say the rotation of their plane

  //! \param atomic it is opened for atomic modesetting: of several graphics devices, one that
  //! does not have it is not the one that is used
  bool OpenDrm(bool needConnector, bool atomic = false);
  drm_fb* DrmFbGetFromBo(struct gbm_bo* bo);
  uint32_t DrmOpaqueFbGetFromBo(struct gbm_bo* bo);
  //! \brief The lines that the selected mode scans out: its own or, frame packed, those of
  //! both eyes and of the gap between them (STEREO::ScanoutHeight())
  uint32_t ScanoutHeight() const;
  const std::vector<std::unique_ptr<CDRMConnector>>& GetConnectors() const
  {
    return m_connectors;
  }
  const std::vector<std::unique_ptr<CDRMCrtc>>& GetCrtcs() const { return m_crtcs; }
  //! Hades: the encoders of the device (for CDRMAtomic::BringBack())
  const std::vector<std::unique_ptr<CDRMEncoder>>& GetEncoders() const { return m_encoders; }
  //! Whether a graphics device that Kodi does not use drives a display
  bool HasOtherDevices() const { return !m_otherDeviceNodes.empty(); }
  //! Turns the outputs of those devices off. The devices are then kept open until
  //! DestroyDrm(): the kernel turns the displays of a device on again when it is closed.
  void DisableOtherDevices();
  //! Hades: whether any output is kept on for its sound: by the user (the file hades-keep-outputs,
  //! KEEP_OUTPUTS) or because its sound is in use (DecideSoundOutputs())
  bool KeepsAnyOutputOn() const;
  //! Hades: whether this output is kept on for its sound. \param node the device
  //! ("/dev/dri/card1"), \param connector the name of the output ("DP-1")
  bool KeepsOutputOn(const std::string& node, const std::string& connector) const;
  //! Hades: what keeps these outputs of a device on, for the log: "hades-keep-outputs", "the
  //! sound in use", or both
  std::string KeptBy(const std::string& node, const std::vector<std::string>& connectors) const;
  /*!
   * \brief Hades: which outputs carry the sound that the audio engine uses
   *        (KEEP_OUTPUTS::OutputsForSound(), with KODI::UTILS::CSoundOutputsInUse): they are kept
   *        on until Kodi ends (m_soundKept only grows), and each is said once in the log
   * \param others the other graphics devices that drive a display, as SurveyDevice() found them
   */
  void DecideSoundOutputs(const std::vector<KEEP_OUTPUTS::GraphicsDevice>& others);
  //! Hades: the outputs of a graphics device that Kodi does not use, for DecideSoundOutputs():
  //! asked of the state the driver has (no display is probed), with its PCI address
  static KEEP_OUTPUTS::GraphicsDevice SurveyDevice(int fd, const std::string& node);
  //! Hades: this device, as SurveyDevice() gives the others
  KEEP_OUTPUTS::GraphicsDevice SurveyOwnDevice() const;

public:
  //! Hades: the EDID of a display that a sound output plays to (its ELD names it), from the
  //! output of this device that has it, or of the other devices as they were surveyed for the sound
  //! (DecideSoundOutputs()); empty where no connected output has it. For the speakers that a
  //! receiver on an output of its own declares (SpeakerPlan.h).
  std::vector<uint8_t> EdidOfSoundDisplay(const KODI::UTILS::DisplayIdentity& identity) const;

protected:
  //! Hades: the audio engine says other outputs now (another audio output was chosen) since the
  //! outputs that Kodi does not use were turned off: the outputs that carry their sound now are
  //! kept on, and an output of another device that was turned off comes back (TurnOffOtherDevice()
  //! once more, after the console has it back); one of this device does not (see the definition)
  void ReconsiderSoundOutputs();
  //! Hades: whether ReconsiderSoundOutputs() has something to do
  bool SoundOutputsChanged() const;
  //! Hades: whether the turning off of the outputs that Kodi does not use waits a while more for
  //! the audio engine to say which audio outputs it uses (looked at again each SOUND_RECHECK,
  //! SOUND_WAIT at most from the first wait)
  bool WaitsForSoundOutputs();
  static constexpr std::chrono::seconds SOUND_WAIT{30}; //!< see WaitsForSoundOutputs()
  //! (1 s: a change of mode that waits for those outputs, CDRMAtomic::DrmAtomicCommit(), goes out
  //! within a second of the engine's answer; it was 5 s, with no mode waiting)
  static constexpr std::chrono::seconds SOUND_RECHECK{1};
  //! Hades: the wait of WaitsForSoundOutputs() is over (the engine never said)
  bool SoundWaitOver() const;
  //! Hades: a move to another output (PlanOutputMove()) follows the outputs that carry the sound in
  //! use as the turning off does: decided now when the audio engine has said them and nothing was
  //! turned off yet (with the file alone while the turning off would still wait for the engine)
  void DecideSoundBeforeMove();
  bool m_moveBeforeSoundTold{false}; //!< Hades: see DecideSoundBeforeMove()
  //! Hades: turns off the outputs of another device that are not kept on, with that device open on
  //! fd, which is held when anything was turned off or is kept on, and closed otherwise
  void TurnOffOtherDevice(const std::string& node, int fd, bool held = false);
  //! Hades: the devices of which an output no longer carries the sound in use (DecideSoundOutputs())
  std::set<std::string> m_soundDropped;
  //! Hades: whether an output of this device no longer carries the sound in use since it was last asked
  bool TakeOwnSoundDropped();
  //! Hades: the outputs kept on because their sound is in use, as (node, name)
  std::set<std::pair<std::string, std::string>> m_soundKept;
  //! Hades: outputs of this device whose sound is in use now, which Kodi turned off before: lit
  //! again in the next commit that changes a display mode anyway (CDRMAtomic::BringBack())
  std::vector<std::string> m_soundBringBack;
  //! Hades: whether this way of modesetting lights such an output again (atomic modesetting)
  virtual bool BringsBackOutputs() const { return false; }
  //! Hades: adds an output of this device to m_soundBringBack, says so, and tells the user once in
  //! a run for each output (m_soundBringBackTold)
  //! \param why why it is off, for the log
  void QueueSoundBringBack(CDRMConnector& connector, const char* why);
  //! Hades: the outputs that the user was told of by QueueSoundBringBack(), each once in a run
  std::set<std::string> m_soundBringBackTold;
  //! Hades: the generation of KODI::UTILS::CSoundOutputsInUse that the last decision was made with
  uint64_t m_soundGeneration{0};
  //! Hades: an output of this device got, lost or changed its display since the last decision
  //! (RefreshOtherOutputs()): KEEP_OUTPUTS::DecideSoundAgain()
  bool m_ownOutputsChanged{false};
  //! Hades: the outputs of this device that a display was plugged into while Kodi ran
  //! (RefreshOtherOutputs()), for what the log says of one that is lit for its sound
  std::set<std::string> m_hotplugConnected;
  //! Hades: the Expert setting "Keep the display of the audio output on"
  //! (audiooutput.hadeslightforsound; KEEP_OUTPUTS::OutputsForSound(): lightOthers) as it is now; a
  //! change of it moves the generation of KODI::UTILS::CSoundOutputsInUse (Touch()), and is decided
  //! again as a change of the sound in use is (SoundOutputsChanged())
  static bool LightOthersForSound();
  //! Hades: the outputs not used by Kodi were turned off once (DisableOtherDevices())
  bool m_otherOutputsDone{false};
  //! Hades: the other devices as DisableOtherDevices() found them, for ReconsiderSoundOutputs()
  std::vector<KEEP_OUTPUTS::GraphicsDevice> m_otherSurveys;
  //! Hades: the node of each device of m_otherDeviceFds
  std::vector<std::string> m_otherDeviceFdNodes;
  //! Hades: what DecideSoundOutputs() said last of what was not certain, so that it is said once
  std::vector<std::string> m_soundNotesTold;
  //! Hades: when DisableOtherDevices() first waited for the audio engine to say its outputs
  std::optional<std::chrono::steady_clock::time_point> m_soundWaitSince;
  //! Hades: says, once, which entries of hades-keep-outputs name none of the outputs of this
  //! device and of those that DisableOtherDevices() looked at, and which outputs of this device
  //! that it names drive nothing (DisableOtherOutputs() says what became of the others)
  void ReportKeptOutputs();
  //! Hades: the outputs of the other devices that DisableOtherDevices() looked at, as (node,
  //! name), for ReportKeptOutputs()
  std::vector<std::pair<std::string, std::string>> m_keepSeen;
  bool m_keepReported{false}; //!< Hades: see ReportKeptOutputs()

  int m_fd{-1};
  CDRMConnector* m_connector{nullptr};
  CDRMEncoder* m_encoder{nullptr};
  CDRMCrtc* m_crtc{nullptr};
  CDRMCrtc* m_old_crtc{nullptr};
  CDRMCrtc* m_orig_crtc{nullptr};
  CDRMPlane* m_video_plane{nullptr};
  CDRMPlane* m_gui_plane{nullptr};
  drmModeModeInfo* m_mode = nullptr;
  //! Hades: the 48 Hz modes that SetMode() makes for a video ("Try 48 Hz on this display",
  //! windowing/Mode48.h), which are in no read of the connector: two, so that the one selected
  //! before stays as it was for ReselectMode()
  drmModeModeInfo m_doubled[2]{};
  //! Hades: what became of the one selected last (MODE48::OUTCOME_*): DoubledModeShown()
  std::atomic<int> m_doubledOutcome{0};
  //! Hades: the selected mode, where it is a 48 Hz mode made for a video, is on the output
  //! (shown) or the driver refused it: the first of the two counts (DoubledModeOutcome())
  void DoubledModeShown(bool shown);

  int m_width = 0;
  int m_height = 0;

  int m_inFenceFd{-1};
  int m_outFenceFd{-1};

  std::vector<std::unique_ptr<CDRMPlane>> m_planes;

  //! Hades: the next commit of a mode makes a move (MoveOutput()), and takes this output, the
  //! one in use before it, off its CRTC; nullptr when there is none to make
  CDRMConnector* m_moveFrom{nullptr};
  //! Hades: what became of the commit that made the last move (TakeMoveResult())
  std::optional<bool> m_moveResult;

private:
  bool FindConnector();
  bool FindEncoder();
  bool FindCrtc();
  //! Hades: whether the mode the console left the output in is one of the resolutions, which Kodi
  //! starts in then (MODELIST::StartsInConsoleMode())
  bool ConsoleModeListed(const drmModeModeInfo& console);
  bool FindPreferredMode();
  bool RestoreOriginalMode();
  RESOLUTION_INFO GetResolutionInfo(drmModeModeInfoPtr mode);
  void PrintDrmDeviceInfo(drmDevicePtr device);

  int m_renderFd{-1};
  const char* m_renderDevicePath{nullptr};

  int m_drm_quirks{0};
  std::string m_driverName; //!< Hades: see DriverName()
  //! Hades: see SetStartChoice()
  static inline std::optional<std::string> s_startUse;
  static inline std::vector<std::string> s_startExclude;
  static std::string AskedAtStart(const std::string& setting)
  {
    return s_startUse ? *s_startUse : setting;
  }
  static inline bool m_chosenAmongDevices{false};
  static inline bool m_useFirstDevice{false};
  //! Whether the device was last asked for with atomic modesetting (OpenDrm()): a later look at
  //! the devices (LookAtOutputs()) leaves out the same ones
  static inline bool m_atomicAsked{false};
  static inline std::atomic<bool> m_otherDevicesPending{false}; //!< see OtherDevicesPending()
  //! What tells this device from the others in the name of an output (DRMOutputChoice.h), when
  //! it was chosen among several. Empty when there was nothing to choose: it is the driver then.
  std::string m_deviceName;
  //! How many of the other devices that have outputs (m_otherOutputs) come before this one in
  //! the order in which the devices are looked at
  int m_devicePosition{0};
  //! The outputs of the other graphics devices that Kodi could use, as they were when this one
  //! was chosen: the settings offer the connected ones after those of this device.
  std::vector<std::vector<DRMOutput>> m_otherOutputs;
  //! The primary nodes of the graphics devices that Kodi does not use and that drive a display
  std::vector<std::string> m_otherDeviceNodes;
  //! Those devices, held open once their outputs were turned off
  std::vector<int> m_otherDeviceFds;
  DRMLook m_lookAtStart; //!< see LookAtStart()
  std::string m_node; //!< see GetNode()
  //! Hades: the output that Kodi took over when it started, which the end of Kodi puts back in the
  //! mode it was in (RestoreOriginalMode()), also after a move to another output
  uint32_t m_origConnectorId{0};
  //! Hades: the picture that output showed when Kodi took it over (its frame buffer, as GETFB described it then),
  //! which RestoreOriginalMode() puts back only while that frame buffer is still the same one
  struct OrigFb
  {
    uint32_t id{0};
    uint32_t width{0};
    uint32_t height{0};
    uint32_t pitch{0};
    uint32_t bpp{0};
  } m_origFb;
  //! Hades: m_origFb as GETFB describes the frame buffer of that id now (nothing where there is none)
  OrigFb DescribeFb(uint32_t id) const;
  std::vector<std::unique_ptr<CDRMConnector>> m_connectors;
  std::vector<std::unique_ptr<CDRMEncoder>> m_encoders;
  std::vector<std::unique_ptr<CDRMCrtc>> m_crtcs;
  // 8-bit formats first: Direct-to-Plane needs full 8-bit alpha for GUI overlay.
  // 10-bit formats are available for single-plane HDR rendering when requested.
  std::vector<outputformat> m_output_formats = {{DRM_FORMAT_ARGB8888, 8, 8, false, {}},
                                                {DRM_FORMAT_XRGB8888, 8, 0, false, {}},
                                                {DRM_FORMAT_ARGB2101010, 10, 2, false, {}},
                                                {DRM_FORMAT_XRGB2101010, 10, 0, false, {}},
                                                // nvidia-drm offers 10 bits only in BGR order.
                                                {DRM_FORMAT_ABGR2101010, 10, 2, false, {}},
                                                {DRM_FORMAT_XBGR2101010, 10, 0, false, {}},
                                                // Half-float components (bpp 16), for a driver
                                                // whose EGL has a window of them and none of 10
                                                // bits: CWinSystemGbmEGLContext::ChooseEGLConfig().
                                                {DRM_FORMAT_ABGR16161616F, 16, 16, false, {}},
                                                // Hades (2.0): 16-bit unsigned normalized
                                                // components (bpp 16), for Kodi's own buffers on
                                                // amdgpu only (DeepRgb.h), never for a window
                                                {DRM_FORMAT_XBGR16161616, 16, 0, false, {}},
                                                {DRM_FORMAT_ABGR16161616, 16, 16, false, {}}};
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
