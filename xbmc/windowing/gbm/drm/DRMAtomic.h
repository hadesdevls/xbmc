/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DRMCommittedMode.h"
#include "DRMKeepOutputs.h"
#include "DRMModesetRetry.h"
#include "DRMUtils.h"
#include "DVFrameTest.h"
#include "utils/log.h"
#include "utils/DVBridgeDiagnosticState.h"
#include "windowing/gbm/RefreshGrid.h"

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

class CDRMAtomic : public CDRMUtils
{
public:
  CDRMAtomic() = default;
  ~CDRMAtomic() override;
  void FlipPage(struct gbm_bo* bo, bool rendered, bool videoLayer, bool async) override;
  bool SetVideoMode(const RESOLUTION_INFO& res, struct gbm_bo* bo) override;
  bool SetActive(bool active) override;
  //! The CRTC is meant to be on (false while DPMS keeps the display off).
  bool IsActive() const { return m_active; }
  bool InitDrm() override;
  void DestroyDrm() override;
  bool SupportsFencing() override { return true; }
  bool AddProperty(CDRMObject* object, const char* name, uint64_t value);
  // A commit of a request of its own: rejected properties must not be paired with a new
  // framebuffer. modeset allows a modeset (also allowed when one is pending); leave it off for
  // commits that change neither the mode nor anything else that needs one. The commit waits
  // for its flip, unless ahead is given and true and no modeset is allowed: then it returns at
  // once, with the in-fence that the caller has set (SetInFenceFd()), and the flip is told by
  // an out-fence (TakeOutFenceFd()). On return ahead tells whether the commit was one that
  // does not wait.
  bool FlipPageTransactional(struct gbm_bo* bo, bool modeset, bool* ahead = nullptr);
  bool TestFramebuffer(struct gbm_bo* bo) override;
  std::optional<bool> TestFramePacked(struct gbm_bo* bo, std::string& why) override;
  std::optional<bool> TestFramePackedMode(const drmModeModeInfo& mode,
                                          struct gbm_bo* bo,
                                          std::string& why) override;
  //! Hades: a frame alone, in a request of its own: this buffer on the output plane, as every
  //! frame sets it, and nothing else. What is queued, and a modeset that is pending, stay for the
  //! next commit. The commit waits for its flip. False when it cannot be made, or the driver
  //! refuses it (nothing then changed).
  bool FlipPageAlone(struct gbm_bo* bo);
  bool TakeFlipRefused() override { return std::exchange(m_flipRefused, false); }
  bool TakeFlipDropped() override { return std::exchange(m_flipDropped, false); }
  bool LastBufferTaken() const override { return m_bufferTaken; }
  FloatRefusal RefusedForBuffer(struct gbm_bo* bo) override;
  /*!
   * \brief Hades: a property of the user's choice (the colour format, the depth of the link): added
   * to
   *        the request, and where the driver refuses the request, tested again with \p instead
   *        for it (a mode that the driver cannot carry in that format must not stop the change of
   *        mode of a video). Cleared with each request: asked again with the next one.
   */
  bool AddSoftProperty(CDRMObject* object, const char* name, uint64_t value, uint64_t instead);
  //! Optional content levels. Failure keeps the previous HDR signal on the same connector.
  bool TryFrameLight(uint64_t value, uint64_t instead);
  //! The caller must clear a previous packet if adding the new one failed.
  bool TryHDR10Plus(uint64_t value);
  //! Hades: the soft properties whose refusal made a test pass, with the values asked for, since
  //! the last time this was asked: (property, value)
  std::vector<std::pair<std::string, uint64_t>> TakeSoftRefused()
  {
    return std::exchange(m_softRefused, {});
  }
  void AllowModeset() override
  {
    m_need_modeset = true;
    m_modesetRetry.Asked();
  }
  //! Hades: a change of mode that the driver kept refusing was given up since the last question
  //! (CModesetRetry)
  bool TakeModesetGivenUp() override { return std::exchange(m_modesetGivenUp, false); }
  //! Hades: a change of mode that the driver refused waits to be asked for again (CModesetRetry)
  bool ModesetRetryPending() const { return m_modesetRetry.Pending(); }
  //! Hades: a commit of the ordinary output is due now that only a frame carries: a change of mode
  //! that the driver refused, asked for again (CModesetRetry), or the turning off of the outputs
  //! that Kodi does not use. An interface with nothing that changes draws no frame, and they waited
  //! for one (the window system asks for it: CWinSystemGbm::AskFrameForCommit())
  bool CommitDue() const;
  //! Hades: the next commit would carry more than a framebuffer: properties added since the last
  //! one, or a modeset that is pending
  bool HasPendingRequest() const { return m_need_modeset || (m_req && !m_req->Empty()); }
  //! Hades: the next commit is a modeset (the first one, or one asked for)
  bool ModesetPending() const { return m_need_modeset; }
  //! Hades: the selected mode is the one on the output: a commit carried it, and no modeset is
  //! pending (CCommittedMode)
  bool IsSelectedModeCommitted() const { return m_committedMode.Is(m_mode, m_need_modeset); }
  //! Hades: the selected mode is the one that a commit put on the output, whether a modeset is
  //! pending or not: no change of mode is selected (the depth of the link, LinkDepth.h)
  bool SelectedModeOnOutput() const { return m_committedMode.Is(m_mode, false); }
  //! Hades: the mode that Kodi's commits put on the output (CCommittedMode); nullptr where that is
  //! not known
  const drmModeModeInfo* ModeOnOutput() const { return m_committedMode.Known(); }
  //! Hades: what the kernel has now: whether the CRTC is active and its MODE_ID is the selected
  //! mode, by timing (CCommittedMode::SameTiming()); nullopt where that could not be read. Read
  //! from the kernel, as any commit, however made, left it
  std::optional<bool> SelectedModeOnCrtc() const;
  //! Hades: the ioctls of the commits of native output that change nothing but the picture since
  //! the last call (CDVFrameTest): the tests made before them, the ones committed without a test,
  //! and the time of the commits that did not wait for their flip
  struct DVFrameIoctls
  {
    unsigned int tested = 0;
    double testSumMs = 0.0;
    double testMaxMs = 0.0;
    unsigned int untested = 0;
    unsigned int quick = 0;
    double quickSumMs = 0.0;
    double quickMaxMs = 0.0;
  };
  DVFrameIoctls TakeDVFrameIoctls() { return std::exchange(m_dvFrameIoctls, {}); }
  //! Hades: the value of a property in the request being built, nothing when it does not carry it
  std::optional<uint64_t> RequestValue(CDRMObject* object, const char* name) const
  {
    return m_req ? m_req->Value(object, name) : std::nullopt;
  }
  //! Hades: the vendor InfoFrames that nvidia-drm refuses a mode of a 3D layout with, emptied by \p add
  //! in the request it adds to where that request would carry one (STEREO::EmptiedWithMode()): with
  //! the commit of \p mode (CWinSystemGbm::PrepareStereoInfoFrame()) and in its tests
  //! (AskFramePacked()), by this one decision (issue #33). The names of those it emptied.
  std::vector<const char*> AddLayoutModeInfoFramesOff(
      const drmModeModeInfo& mode,
      const std::function<bool(CDRMObject*, const char*, uint64_t)>& add) const;
  //! Hades: the last commit did not go out as it was asked: the driver refused it, or its test
  //! (the frame then went out with the request before it), or there was no framebuffer
  bool LastCommitRefused() const { return m_lastCommitRefused; }
  //! Hades: when the driver last took a commit that changed the mode, whichever way it went out
  //! (FlipPage(), FlipPageTransactional() of native Dolby Vision and its end, the output turned off
  //! and on): FRL_MODE_CHANGE::Fallback()
  std::optional<std::chrono::steady_clock::time_point> LastModesetAt() const
  {
    return m_lastModesetAt;
  }
  //! Hades: when the output refreshed last (RefreshGrid.h). Read from any thread
  CRefreshGrid& RefreshGrid() { return m_refreshGrid; }
  //! Hades: ... with the flip of the last commit that did not wait, once it came. Main thread
  void ReadRefreshFence();
  //! Hades: the refresh period of the mode in ns (0: no mode)
  int64_t RefreshPeriodNs() const;
  //! Hades: the error (an errno) of the last test that the driver refused while the request
  //! carried an HDR10+ InfoFrame, which was then tested again without it; nothing since it was
  //! asked last
  std::optional<int> TakeHDR10PlusTestError() { return std::exchange(m_hdr10PlusTestError, {}); }
  //! Hades: which request what is added now goes in: one more each time a request is finished
  //! (it went out, or the driver refused it or its test and it was dropped). A change that was
  //! added to the request of an earlier generation has gone out, or not, by now.
  uint64_t RequestGeneration() const { return m_requestGeneration; }

  // Probe whether any DRM device supports atomic modesetting, with no
  // connector required. Used to decide atomic-vs-legacy before falling back.
  static bool SupportsAtomicModesetting();

  /*!
   * \brief Hades: what the driver said of the refusal of a request of native Dolby Vision output
   *        or of the HDR10 depth guard: the names of the bits of the connector's read-only
   *        property DVBRIDGE_REFUSED, read now (empty when it has no such property, or names
   *        nothing)
   */
  std::vector<std::string> ReadRefused() const;
  //! ... what it said at the last refusal of a transport commit (of native Dolby Vision output)
  //! since the output was captured for native output (ClearDVRefused()) or since one was
  //! accepted; empty otherwise (any thread)
  std::vector<std::string> DVRefused() const
  {
    std::unique_lock lock(m_dvRefusedLock);
    return m_dvRefused;
  }
  void ClearDVRefused()
  {
    std::unique_lock lock(m_dvRefusedLock);
    m_dvRefused.clear();
  }
  //! A transport commit was refused: what the driver said of it is kept for DVRefused() (Hades:
  //! also a commit of the output as it is that native output had, CWinSystemGbm::LookAtLinkStatus())
  void KeepDVRefused();
  enum class PropertyTest
  {
    ACCEPTED,
    REFUSED,
    UNSUPPORTED, //!< the connector has no such property
  };
  /*!
   * \brief Hades: whether the driver would take the connector with this value of a property, the
   *        rest as it is now: a commit that only asks (TEST_ONLY), of a request of its own, with
   *        a modeset allowed. Nothing is changed.
   */
  PropertyTest TestConnectorProperty(const char* name, uint64_t value);
  //! Hades: the same, for several properties of the connector in one TEST_ONLY commit
  PropertyTest TestConnectorProperties(
      const std::vector<std::pair<const char*, uint64_t>>& properties);

  /*!
   * \brief Hades: whether the driver would take a move to another output of the device
   *        (PlanOutputMove()) as the commit that makes it asks for it, with bo, a buffer of the
   *        size of the window there, on its plane: a commit that only asks (TEST_ONLY), of a
   *        request of its own. Nothing is changed.
   * \param[out] why what the driver said, for the log, when it would not
   */
  bool TestOutputMove(const OutputMove& move, struct gbm_bo* bo, std::string& why);

private:
  bool DrmAtomicCommit(int fb_id, int flags, bool rendered, bool videoLayer,
                       bool strict = false);
  //! Hades: TestFramePacked() and TestFramePackedMode(): a test commit of the frame-packed mode
  //! \p asked with \p bo on the output plane, its source \p srcWidth x \p srcHeight
  std::optional<bool> AskFramePacked(const drmModeModeInfo& asked,
                                     uint32_t srcWidth,
                                     uint32_t srcHeight,
                                     struct gbm_bo* bo,
                                     std::string& why);
  //! Hades: the output turned off in a commit of its own, before the change of mode from TMDS to
  //! HDMI FRL that the request carries (FRL_MODE_CHANGE::OffFirst(), FrlModeChange.h); a refusal
  //! leaves the change of mode in one commit, as before
  void CommitOutputOffFirst(std::optional<uint64_t> linkBefore);
  void FinishRequest(bool accepted);
  //! \return whether there was an output to turn off: the commit then carries that too
  //! \param mode (Hades) how an output that the user keeps on is left (KEEP_OUTPUTS::KeepMode):
  //! the one that TestOutputMove() found, in the commit of a move; none otherwise, and it is then
  //! asked of the driver first, in a request of its own
  bool DisableOtherOutputs(int& flags, std::optional<KEEP_OUTPUTS::KeepMode> mode = std::nullopt);
  //! Hades: ... in a commit of its own, on nvidia-drm: asked for in the commit of a frame, it sets
  //! the output of Kodi up again too, and the display goes black for a moment
  void CommitOtherOutputsOff();
  //! Hades: what turning off the outputs that Kodi does not use asks for (AddOtherOutputsOff())
  struct OtherOutputsOff
  {
    int off{0}; //!< CRTCs that go off
    bool changes{false}; //!< whether anything is asked at all
    std::vector<std::string> kept; //!< outputs the user keeps on that stay on
    std::vector<std::string> keptOff; //!< outputs the user keeps on that go off (KeepMode::OFF)
    //! Hades: the output that Kodi leaves in a move, kept on for its sound, when it goes off all
    //! the same (KEEP_OUTPUTS::LeftOutputStays()); empty otherwise
    std::string leftOff;
    //! Hades: the outputs that go off, with the CRTC each was on (for BringBack())
    std::vector<std::pair<std::string, const CDRMCrtc*>> offOutputs;
    //! Hades: one CRTC at a time (KEEP_OUTPUTS::COutputsOffRetry): the one that goes off, and
    //! whether others are left for the next commit
    uint32_t onlyCrtc{0};
    bool more{false};
  };
  //! Hades: lights again, in this commit, which changes a mode, the outputs of this device whose
  //! sound is in use now and which Kodi turned off before (m_soundBringBack), as the driver takes
  //! it with the rest of the commit (TEST_ONLY first, KEEP_OUTPUTS::BringBackWays()); whether it
  //! added anything
  bool BringBack(int flags);
  bool BringsBackOutputs() const override { return true; }
  //! Hades: a black picture for such an output, where the driver needs a plane on a CRTC that is on
  struct BlackPicture
  {
    uint32_t handle{0};
    uint32_t fb{0};
    uint64_t size{0};
  };
  bool MakeBlackPicture(BlackPicture& picture, uint32_t width, uint32_t height) const;
  //! Hades: of an output lit again, the blob of its mode and its black picture: kept until Kodi
  //! ends, as a request that the driver took may be committed again (FinishRequest())
  struct LitAgain
  {
    CDRMPropertyBlob mode;
    BlackPicture black;
    std::vector<CDRMPropertyBlob> before; //!< the blobs of earlier tries
  };
  std::map<std::string, LitAgain> m_litAgain;
  //! Hades: the outputs that this commit lights again, said when it is taken or refused
  std::vector<std::string> m_bringingBack;
  //! Hades: of each output of this device that Kodi turned off, the CRTC and the mode it had
  struct OffOutput
  {
    uint32_t crtcId{0};
    drmModeModeInfo mode{};
    bool hasMode{false};
  };
  std::map<std::string, OffOutput> m_offOutputs;
  using AddFunction = std::function<void(CDRMObject*, const char*, uint64_t)>;
  /*!
   * \brief Hades: gives add what turns off the outputs that Kodi does not use: every CRTC that is
   *        on but except, with its planes and the outputs on it but exceptConnector. A CRTC that
   *        drives an output that the user keeps on (hades-keep-outputs) is left as mode says.
   * \param leaving the output that Kodi leaves in a move (nullptr)
   * \param leavingKept (Hades) that output is kept on for its sound and keeps its own CRTC: it
   *        stays on as KEEP_OUTPUTS::LeftOutputStays() says, and goes off otherwise
   */
  OtherOutputsOff AddOtherOutputsOff(const AddFunction& add,
                                     const CDRMCrtc* except,
                                     const CDRMConnector* exceptConnector,
                                     const CDRMConnector* leaving,
                                     KEEP_OUTPUTS::KeepMode mode,
                                     bool leavingKept = false) const;
  //! Hades: the commit that carried the turning off of those outputs was refused: it is asked for
  //! again a while later, three times at most for a mode
  void OtherOutputsOffRefused(int error);
  //! Hades: says what became of the outputs the user keeps on, when it is not what it said last
  void LogKeptOutputs(const OtherOutputsOff& done, KEEP_OUTPUTS::KeepMode mode, int refusedError);
  void LogDVFailure(const char* stage, int error);
  DVBRIDGE::DiagnosticFailures m_dvFailures;
  bool m_dvCommitReported{false};
  mutable std::mutex m_dvRefusedLock;
  std::vector<std::string> m_dvRefused; //!< see DVRefused()

  bool m_need_modeset{true};
  //! Hades: a change of mode that the driver refused, asked for again (CModesetRetry), and
  //! whether one was given up (TakeModesetGivenUp())
  CModesetRetry m_modesetRetry;
  bool m_modesetGivenUp = false;
  void SettleModeset(bool accepted, CModesetRetry::Clock::time_point now);
  //! Hades: the mode that the commits put on the CRTC (IsSelectedModeCommitted())
  CCommittedMode<drmModeModeInfo> m_committedMode;
  //! Hades: which commits are tested first, and what the frames of native output took
  CDVFrameTest m_dvFrameTest;
  DVFrameIoctls m_dvFrameIoctls;
  bool m_active = true;
  bool m_propertyFailure = false;
  struct SoftProperty
  {
    CDRMObject* object;
    std::string name;
    uint64_t value;
    uint64_t instead;
  };
  std::vector<SoftProperty> m_soft; //!< Hades: AddSoftProperty(), of the request being made
  std::vector<std::pair<std::string, uint64_t>> m_softRefused; //!< Hades: TakeSoftRefused()
  //! See TakeFlipRefused(). Kept until it is asked: a commit that is accepted afterwards does
  //! not undo it (a change of mode that was refused is followed by flips in the old mode).
  bool m_flipRefused = false;
  bool m_flipDropped = false; //!< see TakeFlipDropped(); kept until it is asked
  bool m_lastCommitRefused = false; //!< Hades: see LastCommitRefused()
  std::optional<std::chrono::steady_clock::time_point> m_lastModesetAt; //!< Hades: LastModesetAt()
  //! Hades: the refresh that a commit taken by the driver went out with (RefreshGrid.h): the flip
  //! of one that waits, now; of one that does not, when its fence (a copy) tells it
  void NoteRefresh(int flags, bool rendered);
  KODI::WINDOWING::GBM::CRefreshGrid m_refreshGrid;
  int m_refreshFence{-1};
  bool m_bufferTaken = true; //!< Hades: see LastBufferTaken()
  std::optional<int> m_hdr10PlusTestError; //!< Hades: see TakeHDR10PlusTestError()
  //! Hades: a request that changes the colour tag of the output to BT.2020 (Colorspace
  //! BT2020_RGB), refused: kodi.log says so, and whether the same request with the tag that the
  //! output has now is taken, once until a colour tag goes out
  void TellBt2020Refused(int refused, int flags);
  bool m_bt2020RefusalSaid{false};
  uint64_t m_requestGeneration = 0; //!< Hades: see RequestGeneration()
  //! Hades: a copy of the last request whose test was refused and told (TakeFlipRefused()), and
  //! the flags of its commit, for RefusedForBuffer()
  struct AtomicReqFree
  {
    void operator()(drmModeAtomicReqPtr p) const { drmModeAtomicFree(p); }
  };
  std::unique_ptr<drmModeAtomicReq, AtomicReqFree> m_refusedTest;
  int m_refusedFlags = 0;
  //! When to turn off the outputs Kodi does not use (a second monitor)
  std::optional<std::chrono::steady_clock::time_point> m_otherOutputsOff;
  //! Hades: how many commits that turned them off were refused since the last mode
  //! (OtherOutputsOffRefused())
  int m_otherOutputsTries{0};
  //! Hades: how a refusal is asked again, all at once and then one CRTC at a time
  KEEP_OUTPUTS::COutputsOffRetry m_offRetry;
  //! Hades: in the commit of a move every other output goes off at once, whatever was refused
  //! before
  bool m_offAllAtOnce{false};
  //! Hades: how the next move leaves the outputs the user keeps on, as TestOutputMove() found that
  //! the driver takes it
  std::optional<KEEP_OUTPUTS::KeepMode> m_moveKeepMode;
  int m_moveKeepError{0}; //!< Hades: what the driver said of the last way it did not take there
  //! Hades: the output that the next move leaves is kept on for its sound and keeps its own CRTC
  //! (TestOutputMove(); it stays on as KEEP_OUTPUTS::LeftOutputStays() says)
  bool m_moveLeftKept{false};
  //! Hades: the output that the move in this commit leaves, kept on for its sound, which goes off
  //! all the same (DisableOtherOutputs()): lit again later once the move is taken (BringBack())
  CDRMConnector* m_moveLeftOff{nullptr};
  //! Hades: what LogKeptOutputs() said last
  std::string m_keptLogged;

  class CDRMAtomicRequest
  {
  public:
    CDRMAtomicRequest();
    ~CDRMAtomicRequest() = default;
    CDRMAtomicRequest(const CDRMAtomicRequest& right) = delete;

    drmModeAtomicReqPtr Get() const { return m_atomicRequest.get(); }
    //! Hades: no property has been added
    bool Empty() const { return m_atomicRequestItems.empty(); }

    bool AddProperty(CDRMObject* object, const char* name, uint64_t value);
    //! Hades: the objects of which this request names the property (FenceFallback())
    std::vector<CDRMObject*> Naming(const char* name) const;
    //! Hades: the value of a property in this request, nothing when it does not carry it
    std::optional<uint64_t> Value(CDRMObject* object, const char* name) const;
    //! Hades: the blob of the mode that this request carries lives as long as it does (a blob
    //! that is destroyed gives its id back to the kernel, which gives it to the next one)
    void KeepModeBlob(CDRMPropertyBlob blob) { m_modeBlob = std::move(blob); }
    void CacheProperties();
    void LogAtomicRequest();
    void LogAtomicRequest(uint8_t logLevel) { LogAtomicRequest(logLevel, m_atomicRequestItems); }

    //! (Hades: \p logLevel of the lines; an error, as before, where nothing else is said)
    static void LogAtomicDiff(CDRMAtomicRequest* current,
                              CDRMAtomicRequest* old,
                              int logLevel = LOGERROR);

  private:
    static void LogAtomicRequest(
        uint8_t logLevel, std::map<CDRMObject*, std::map<uint32_t, uint64_t>>& atomicRequestItems);

    std::map<CDRMObject*, std::map<uint32_t, uint64_t>> m_atomicRequestItems;
    CDRMPropertyBlob m_modeBlob; //!< Hades: see KeepModeBlob()

    struct DrmModeAtomicReqDeleter
    {
      void operator()(drmModeAtomicReqPtr p) const;
    };

    std::unique_ptr<drmModeAtomicReq, DrmModeAtomicReqDeleter> m_atomicRequest;
  };

  CDRMAtomicRequest* m_req = nullptr;
  std::deque<std::unique_ptr<CDRMAtomicRequest>> m_atomicRequestQueue;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
