/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "OwnScanout.h"
#include "WinSystemGbm.h"
#include "utils/EGLFence.h"
#include "utils/EGLUtils.h"
#include "windowing/linux/WinSystemEGL.h"

#include <atomic>
#include <memory>
#include <set>
#include <string>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

class CVaapiProxy;

class CWinSystemGbmEGLContext : public KODI::WINDOWING::LINUX::CWinSystemEGL, public CWinSystemGbm
{
public:
  ~CWinSystemGbmEGLContext() override = default;

  bool DestroyWindowSystem() override;
  bool CreateNewWindow(const std::string& name, bool fullScreen, RESOLUTION_INFO& res) override;
  bool DestroyWindow() override;
  void SetDirtyRegions(const CDirtyRegionList& dirtyRegions) override
  {
    // (Hades: not in the window while the frames go into buffers of Kodi's own, OwnScanoutOn())
    if (!OwnScanoutOn())
      m_eglContext.SetDamagedRegions(dirtyRegions);
  }
  //! Hades: 0 (nothing of an earlier frame is kept) for buffers of Kodi's own, and for the first
  //! frames of the window after them: what EGL counts of the window knows nothing of the frames
  //! that went out through those
  int GetBufferAge() override
  {
    return OwnScanoutOn() || m_ownFullFrames > 0 ? 0 : m_eglContext.GetBufferAge();
  }
  int GetOutputBitDepth() const override
  {
    if (const int bits = m_ownBits)
      return bits;
    return m_eglContext.GetConfigAttrib(EGL_RED_SIZE);
  }
  bool HasFloatOutput() const override;
  //! Hades: the window's buffer has more than 8 bits per component (the depth of the link,
  //! LinkDepth.h)
  bool OutputBufferDeep() const override;
  bool SupportsFloatOutput() const override { return m_floatOutputSupported; }
  //! \brief A new video starts (any thread): a half-float output that failed in the last one
  //! is tried again with it
  //! \param displayChanged the display is connected again or has another EDID (DVNewVideo()):
  //!        what failed before counts no more. That is seen only for a display that has offered
  //!        Dolby Vision since Kodi started: no other one is looked at again, as in Kodi, and
  //!        with those a half-float output that keeps failing waits its videos out.
  void VideoStarted(bool displayChanged)
  {
    if (displayChanged)
      ++m_displayChanges;
    ++m_videosStarted;
  }
  //! Hades: Kodi moved to another output (CWinSystemGbm::ChangeScreen()): as a display that has
  //! changed, what failed before counts no more
  void OnOutputMoved() override { ++m_displayChanges; }

  bool BindTextureUploadContext() override;
  bool UnbindTextureUploadContext() override;
  bool HasContext() override;

  bool SetVideoOutput(const VideoPicture* videoPicture) override;

  //! Hades: the frames go out through buffers that Kodi allocates itself (COwnScanout), not
  //! through the window of EGL: output of more than 8 bits where EGL has no window of them
  bool OwnScanoutOn() const { return m_ownScanout != nullptr; }
  /*!
   * \brief Hades: the card "3D: frame packing" of Check this setup (FramePackingCheck.h): whether
   *        the driver takes the frame-packed mode that the display declares, with the buffers that
   *        a 3D video would go out in, asked in test commits only. On the render thread, with no
   *        video playing.
   * \return the answer, a line of JSON (FP_CHECK::PROPERTY)
   */
  std::string FramePackingCheck();

protected:
  CWinSystemGbmEGLContext(EGLenum platform, std::string const& platformExtension)
    : CWinSystemEGL{platform, platformExtension}
  {
  }

  /**
   * Inheriting classes should override InitWindowSystem() without parameters
   * and call this function there with appropriate parameters
   */
  bool InitWindowSystemEGL(EGLint renderableType, EGLint apiType);
  bool ChooseEGLConfig(EGLint renderableType, int bitDepth = 8);
  virtual bool CreateContext() = 0;
  virtual int VideoOutputBitDepth(const VideoPicture* picture) const;
  //! Hades: SetVideoOutput() for this picture keeps the output surface as it is (the EGL config
  //! that it picks has the native format of the one in use). The config in use stays.
  bool VideoOutputKeepsSurface(const VideoPicture* picture);
  //! \brief A half-float output may be chosen for video of more than 8 bits (see the definition)
  bool FloatOutputUsable() const;
  //! \brief Replace the output surface by one of another format; the EGL context stays
  //! \param[out] bo the buffer of its first swap, what the plane is given next
  bool CreateOutputSurface(uint32_t format, struct gbm_bo*& bo);
  //! \brief The plane that shows the output takes the format of the buffers of a new surface
  void SetOutputPlaneFormat(struct gbm_bo* bo);
  //! \brief The half-float output could not be used: it is not chosen again for this video
  void FloatOutputFailed(const char* reason);
  //! \brief Once in every presentation pass: when the driver refused a commit and the output is
  //! a half-float one, the 8-bit output is put back
  //! \param rendered a buffer was flipped in this pass
  void CheckFloatOutput(bool rendered);
  //! \brief Hades: what the refusal that CheckFloatOutput() was told of was about: asked of the
  //! driver with an 8-bit buffer of the output in place of the frame's (RefusedForBuffer())
  FloatRefusal RefusalAboutBuffer();

  // Hades: output of more than 8 bits through buffers of Kodi's own (COwnScanout)
  //! \brief The frame drawn is presented: the window's buffers are swapped (eglSwapBuffers()), or
  //! the frame is done in Kodi's own buffer, which Kodi's commit takes next
  bool SwapOutputBuffers();
  //! \brief The buffer the next frame is drawn into is bound (Kodi's own buffers only; the
  //! window's otherwise, as it is). When none is free the output goes back to the window.
  void BindOwnBack();
  //! \brief Video of this depth goes out through Kodi's own buffers here: the switch of
  //! advancedsettings.xml says so, or nvidia-drm has planes and no EGL window of that depth
  bool OwnScanoutWanted(int bitDepth);
  //! \brief Kodi's own buffers made, checked and put in place of the window's
  //! \param deepRgb Hades (2.0): those of 16-bit components alone, for RGB at 12 bits on amdgpu
  //!        (DeepRgb.h, DeepRgbFollow())
  bool OwnScanoutStart(int bitDepth, bool deepRgb = false);
  //! \brief Hades (2.0): HDR as RGB at 12 bits from Kodi's own buffers of 16-bit components where
  //! DeepRgb.h says so (asked by the GLES window system once the depth of HDR on the link is
  //! known); back to the window's buffers where it says so no more
  //! \param why what changed, for the log, when \p wanted is false
  void DeepRgbFollow(bool wanted, const char* why);
  //! \brief Back to the window's buffers (which stayed, unswapped); a failure keeps Kodi's own
  //! from this video, as a half-float output that failed
  void OwnScanoutStop(const std::string& why, bool failed);
  //! \brief Kodi's own buffers made again for a window made anew during the video they were made
  //! for (CreateNewWindow()); the window's buffers otherwise
  void OwnScanoutFollow(int bitDepth);
  //! \brief Once in every presentation pass: Kodi's own buffers that went are destroyed once they
  //! are off the screen
  void OwnScanoutRetire(bool rendered, bool refused);
  //! \brief Hades: a frame-packed mode of nvidia-drm (issue #33, FramePackedOwn.h): the window's
  //! buffer asked in a test commit of the mode, and where the driver refuses it, Kodi's own buffers
  //! of 8 bits made, asked the same and put in place of the window's where the driver takes them.
  //! Nothing in any other mode or with any other driver.
  //! \param window the window's buffer, of its first swap
  void FramePackedOwnStart(struct gbm_bo* window);
  //! \brief Hades (1.3, issue #33): ... before anything of 8 bits, where the video has more than 8
  //! bits (m_framePackedDepth), Kodi's own block-linear buffers of 10 bits (FP_OWN::DeepEyesFormats()),
  //! made, checked and asked in a test commit of the mode as those of 8 bits are, and put in place of
  //! the window's where the driver takes them
  //! \return they are in use
  bool FramePackedDeepStart(struct gbm_bo* window);
  //! \brief Hades: Kodi's own buffers of a frame-packed mode put in place of the window's
  bool FramePackedOwnUse(const std::shared_ptr<COwnScanout>& own);
  //! \brief Hades (1.3): the mode and the display, for a refusal of a commit of a frame-packed mode
  //! with Kodi's own buffers of 10 bits (m_ownFailedKeys)
  std::string FramePackedDeepKey() const;
  //! \brief Hades: the modifiers that the plane of the output takes for a format (none where it
  //! takes none, or the format is not active)
  std::vector<uint64_t> PlaneModifiersOf(uint32_t format) const;

  //! Kodi's own buffers in use
  std::shared_ptr<COwnScanout> m_ownScanout;
  //! ... their bits and whether they are half floats, for other threads (0: none in use)
  std::atomic<int> m_ownBits{0};
  std::atomic<bool> m_ownFloat{false};
  //! Kodi's own buffers that went, until they are off the screen and out of Kodi's queue
  std::vector<std::shared_ptr<COwnScanout>> m_ownRetired;
  unsigned int m_ownRetiredFlips{0};
  //! Frames of the window still to draw in full (GetBufferAge())
  unsigned int m_ownFullFrames{0};
  //! Kodi's own buffers are not tried in this video (they failed in it)
  bool m_ownBlocked{false};
  //! The videos in a row in which they failed; the videos still to start before they are tried
  //! again (as the half-float output: FLOAT_OUTPUT_ATTEMPTS, FLOAT_OUTPUT_WAIT)
  unsigned int m_ownFailures{0};
  unsigned int m_ownWait{0};
  //! A flip of Kodi's own buffers was taken in this video
  bool m_ownShown{false};
  //! Display, mode and format for which they could not be made or checked: not tried again
  std::set<std::string> m_ownFailedKeys;
  //! The format and the modifier of the plane with the window's buffers, put back with them
  uint32_t m_ownWindowFormat{0};
  uint64_t m_ownWindowModifier{0};
  //! The depth of the video that Kodi's own buffers were made for (0: none in use): a window made
  //! anew for another mode during that video has them made again for it (CreateNewWindow())
  int m_ownDepth{0};
  //! Hades (2.0): Kodi's own buffers in use are those of 16-bit components (DeepRgbFollow()): a
  //! window made anew takes them away, and they are asked again once the link of its mode is known
  bool m_ownDeepRgb{false};
  //! Hades (2.0): the depth of the video, as SetVideoOutput() was last told it
  std::atomic<int> m_videoBits{0};
  //! Hades (2.0): DeepRgb.h asked for this answer of the depth question and this video (asked
  //! again after ResetOutputDepth() and SetVideoOutput())
  std::atomic<bool> m_deepRgbAsked{false};
  //! Hades: Kodi's own buffers in use are those of a frame-packed mode (FramePackedOwnStart()), of
  //! 8 bits, or of 10 (1.3, FramePackedDeepStart()): they stay with that mode and go with its window
  bool m_ownFramePacked{false};
  //! Hades (1.3): the depth that the window of a frame-packed mode of nvidia-drm would have had for
  //! the video (CreateNewWindow(), which makes it of 8 bits); 0 in any other mode
  int m_framePackedDepth{0};
  //! ... and a refusal of a commit with them was told (once for each time they are made)
  bool m_ownFramePackedRefused{false};

  EGLint m_renderableType{0};
  bool m_highBitDepthReported{false};
  //! The driver has a half-float output (nvidia-drm). Set with the window; other threads ask
  std::atomic<bool> m_floatOutputSupported{false};
  std::atomic<unsigned int> m_videosStarted{0}; //!< see VideoStarted()
  std::atomic<unsigned int> m_displayChanges{0}; //!< see VideoStarted()
  unsigned int m_floatOutputVideo{0}; //!< the m_videosStarted that the ones below belong to
  unsigned int m_floatOutputDisplay{0}; //!< the m_displayChanges that the failures belong to
  //! A flip of a half-float buffer was accepted in this video, in a pass in which the driver
  //! took every commit
  bool m_floatOutputShown{false};
  //! The half-float output is not chosen in this video
  bool m_floatOutputBlocked{false};
  //! The videos it was last tried with, one after the other, in which it failed
  unsigned int m_floatOutputFailures{0};
  //! Videos still to start before it is tried again, once it has failed in
  //! FLOAT_OUTPUT_ATTEMPTS in a row
  unsigned int m_floatOutputWait{0};

  std::unique_ptr<KODI::UTILS::EGL::CEGLFence> m_eglFence;

  struct delete_CVaapiProxy
  {
    void operator()(CVaapiProxy* p) const;
  };
  std::unique_ptr<CVaapiProxy, delete_CVaapiProxy> m_vaapiProxy;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
