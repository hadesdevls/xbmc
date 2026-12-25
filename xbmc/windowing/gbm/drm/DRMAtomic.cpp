/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DRMAtomic.h"

#include "DRMRequestQueue.h"
#include "DVBridgeRefused.h"
#include "FallbackFrame.h"
#include "LinkStatus.h"
#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "settings/Settings.h"
#include "utils/DRMHelpers.h"
#include "utils/ModeChangeTime.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/gbm/ContentType.h"
#include "windowing/gbm/FrlKeep.h"
#include "windowing/gbm/FrlModeChange.h"
#include "windowing/gbm/HDR10PlusOutput.h"
#include "windowing/gbm/HdmiVrrOff.h"
#include "windowing/gbm/ModesetReport.h"
#include "windowing/gbm/RgbRange.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <errno.h>
#include <optional>
#include <string.h>
#include <thread>
#include <tuple>
#include <utility>

#include <drm_fourcc.h>
#include <drm_mode.h>
#include <fcntl.h>
#include <linux/sync_file.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

using namespace KODI::WINDOWING::GBM;

std::vector<std::string> CDRMAtomic::ReadRefused() const
{
  if (!m_connector)
    return {};
  const std::string property(DVBRIDGE::REFUSED::PROPERTY);
  const auto value = m_connector->ReadPropertyValue(property);
  return value && *value ? m_connector->GetPropertyBitmaskNames(property, *value)
                         : std::vector<std::string>{};
}

void CDRMAtomic::KeepDVRefused()
{
  auto names = ReadRefused();
  std::unique_lock lock(m_dvRefusedLock);
  m_dvRefused = std::move(names);
}

CDRMAtomic::PropertyTest CDRMAtomic::TestConnectorProperty(const char* name, uint64_t value)
{
  if (!m_connector || !m_connector->SupportsProperty(name))
    return PropertyTest::UNSUPPORTED;
  CDRMAtomicRequest request;
  if (!request.AddProperty(m_connector, name, value))
    return PropertyTest::UNSUPPORTED;
  return drmModeAtomicCommit(m_fd, request.Get(),
                             DRM_MODE_ATOMIC_TEST_ONLY | DRM_MODE_ATOMIC_ALLOW_MODESET,
                             nullptr) == 0
             ? PropertyTest::ACCEPTED
             : PropertyTest::REFUSED;
}

CDRMAtomic::PropertyTest CDRMAtomic::TestConnectorProperties(
    const std::vector<std::pair<const char*, uint64_t>>& properties)
{
  if (!m_connector || properties.empty())
    return PropertyTest::UNSUPPORTED;
  CDRMAtomicRequest request;
  for (const auto& [name, value] : properties)
  {
    if (!m_connector->SupportsProperty(name) || !request.AddProperty(m_connector, name, value))
      return PropertyTest::UNSUPPORTED;
  }
  return drmModeAtomicCommit(m_fd, request.Get(),
                             DRM_MODE_ATOMIC_TEST_ONLY | DRM_MODE_ATOMIC_ALLOW_MODESET,
                             nullptr) == 0
             ? PropertyTest::ACCEPTED
             : PropertyTest::REFUSED;
}

void CDRMAtomic::LogDVFailure(const char* stage, int error)
{
  const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  if (!m_dvFailures.Record(now))
    return;
  // Hades: what the driver said of it (DVBRIDGE_REFUSED), where it says
  const std::string refused = DVBRIDGE::REFUSED::Join(DVRefused());
  CLog::Log(LOGERROR,
            "DVBridge: output rejected stage={} errno={} ({}) failures={} connector={} "
            "crtc={} mode={}x{} clock_khz={} gui_plane={} video_plane={}; {}",
            stage, error, strerror(error), m_dvFailures.Count(),
            m_connector ? m_connector->GetId() : 0, m_crtc ? m_crtc->GetId() : 0,
            m_mode ? m_mode->hdisplay : 0, m_mode ? m_mode->vdisplay : 0,
            m_mode ? m_mode->clock : 0, m_gui_plane ? m_gui_plane->GetId() : 0,
            m_video_plane ? m_video_plane->GetId() : 0,
            refused.empty() ? "enable Kodi debug logging for requested properties; collect "
                              "kernel.log for link rejection reason"
                            : "the driver refused it for: " + refused +
                                  " (the kernel log says what it found)");
  // Only formats a property snapshot on the bounded failure path, never per frame.
  // Kodi's existing debug switch controls whether the snapshot is written, except for
  // the first rejection, which is always logged with its properties.
  if (m_req)
  {
    if (m_dvFailures.Count() == 1)
      m_req->LogAtomicRequest(LOGWARNING);
    else
      m_req->LogAtomicRequest();
  }
}

bool CDRMAtomic::DrmAtomicCommit(int fb_id, int flags, bool rendered, bool videoLayer, bool strict)
{
  CDRMCrtc* oldCrtc = m_old_crtc;
  const auto reject = [&]() {
    m_old_crtc = oldCrtc;
    m_lastCommitRefused = true; // (Hades)
    FinishRequest(false);
    return false;
  };
  m_lastCommitRefused = false;
  bool fellBack = false; // (Hades: the request before this one went out in its place)
  // Hades: ... or would have, but cannot show the frame: nothing is committed (FALLBACK_FRAME)
  bool notMade = false;
  // Declared at function scope so the blob outlives drmModeAtomicCommit.
  // DRM requires the blob to remain alive for the duration of the commit;
  // destroying it before the commit returns leaves the atomic request
  // referencing an invalid id and the kernel rejects with EINVAL.
  CDRMPropertyBlob modeBlob;

  // Whether TakeFlipRefused() tells of this commit when the driver refuses it. Not while the
  // output is meant to be off: nothing is shown then, and a refusal says nothing about what
  // would be. Nor when the commit also turns off the outputs Kodi does not use, which may be
  // what the driver refused.
  bool tells = m_active;
  // Hades: the commit that moves Kodi to another output of the device (MoveOutput()): the first
  // one of a mode after it. The output in use before leaves its CRTC and every other output goes
  // off with this commit, and a refusal of it falls back to nothing: the request before it is of
  // the other output, and with this frame, of another size, it would show nothing that is meant.
  // What the screen had stays there, and the caller is told (TakeMoveResult()).
  const bool moving = m_moveFrom && !strict && (flags & DRM_MODE_ATOMIC_ALLOW_MODESET);
  const auto moved = [this](bool taken, int error)
  {
    if (!taken)
      CLog::LogF(LOGWARNING, "the driver refused the move from {} to {} ({}): nothing changed",
                 m_moveFrom->GetName(), m_connector ? m_connector->GetName() : "none",
                 strerror(error));
    // (Hades: the output left, kept on for its sound, that went off with the move: BringBack())
    if (taken && m_moveLeftOff && BringsBackOutputs())
      QueueSoundBringBack(*m_moveLeftOff, "it went off with the move of Kodi to another output");
    m_moveLeftOff = nullptr;
    m_moveFrom = nullptr;
    m_moveResult = taken;
  };
  // Hades: this commit carries the turning off of the outputs that Kodi does not use: a refusal of
  // it asks for that again later (OtherOutputsOffRefused())
  bool othersOff = false;
  if (!strict && !moving && m_otherOutputsOff &&
      std::chrono::steady_clock::now() >= *m_otherOutputsOff)
  {
    m_otherOutputsOff.reset();
    // (Hades: not before the audio engine has said which audio outputs it uses, whose graphics
    // outputs stay on: DecideSoundOutputs())
    if (WaitsForSoundOutputs())
      m_otherOutputsOff = std::chrono::steady_clock::now() + SOUND_RECHECK;
    else
    {
      // (the outputs of the graphics devices that Kodi does not use: not part of this commit)
      DisableOtherDevices();
      // (Hades: nvidia-drm: in a commit of its own, which does not name Kodi's CRTC)
      if (DriverName() == "nvidia-drm")
        CommitOtherOutputsOff();
      else if (DisableOtherOutputs(flags))
      {
        tells = false;
        othersOff = true;
      }
      // (Hades: what of hades-keep-outputs named nothing, once)
      ReportKeptOutputs();
    }
  }
  // Hades: another audio output is in use since the outputs were turned off: the outputs that
  // carry its sound are kept on, and one of another device comes back (ReconsiderSoundOutputs())
  else if (!strict && !moving && SoundOutputsChanged())
    ReconsiderSoundOutputs();
  // Hades: an output of this device that no longer carries the sound in use goes off as an output
  // that Kodi does not use, by the same way (DisableOtherOutputs(), its tests first), with the next
  // commit that may carry it
  if (TakeOwnSoundDropped() && !m_otherOutputsOff)
  {
    m_otherOutputsOff = std::chrono::steady_clock::now();
    m_otherOutputsTries = 0;
    m_offRetry.NewMode();
  }

  // Hades: a commit that changes "Broadcast RGB" allows a mode set (CRgbRange::ChangesRange()).
  // Kodi asks for a change of it only in a commit that allows one already (CRgbRange::Stage():
  // its own mode set, or one that is pending; the transport of native Dolby Vision and its
  // restoration, which set it on i915 and amdgpu, are mode sets): this is the guard for any other
  // request that carries it, which the driver would refuse without it.
  if (!(flags & DRM_MODE_ATOMIC_ALLOW_MODESET) && m_connector &&
      CRgbRange::ChangesRange(RequestValue(m_connector, CRgbRange::PROPERTY),
                              m_connector->GetPropertyValue(CRgbRange::PROPERTY)))
  {
    flags |= DRM_MODE_ATOMIC_ALLOW_MODESET;
    CLog::LogF(LOGINFO, "the commit changes {} on {}: it allows a mode set", CRgbRange::PROPERTY,
               m_connector->GetName());
  }

  // Hades: ... and so does one that changes "content type" (ContentType.h): i915, amdgpu and
  // NVIDIA's driver of Hades set mode_changed for it. Kodi asks for it only in a commit that changes
  // the mode anyway, or in the transport of native Dolby Vision and its end (mode sets): this is the
  // guard for any other request that carries it, which the driver would refuse without it.
  if (!(flags & DRM_MODE_ATOMIC_ALLOW_MODESET) && m_connector)
  {
    const auto asked = RequestValue(m_connector, CONTENT_TYPE::PROPERTY);
    if (asked && m_connector->GetPropertyValue(CONTENT_TYPE::PROPERTY) != asked)
    {
      flags |= DRM_MODE_ATOMIC_ALLOW_MODESET;
      CLog::LogF(LOGINFO, "the commit changes {} on {}: it allows a mode set",
                 CONTENT_TYPE::PROPERTY, m_connector->GetName());
    }
  }

  // Hades: in the commit of a move, the output that Kodi leaves stays on, black, on the CRTC it had,
  // where it is kept on for its sound and Kodi moves to another CRTC, as TestOutputMove() found
  // that the driver takes it (KEEP_OUTPUTS::LeftOutputStays())
  const bool leftStays = moving && KEEP_OUTPUTS::LeftOutputStays(
                                       m_moveLeftKept, true,
                                       m_moveKeepMode.value_or(KEEP_OUTPUTS::KeepMode::UNTOUCHED));

  if (m_old_crtc != nullptr)
  {
    if (m_old_crtc->GetId() != m_crtc->GetId() && !leftStays)
    {
      AddProperty(m_old_crtc, "ACTIVE", 0);
      AddProperty(m_old_crtc, "MODE_ID", 0);
      flags |= DRM_MODE_ATOMIC_ALLOW_MODESET;
    }

    for (const auto& plane : m_planes)
    {
      if (m_gui_plane != nullptr && m_gui_plane->GetId() == plane->GetId())
        continue;
      if (m_video_plane != nullptr && m_video_plane->GetId() == plane->GetId())
        continue;

      uint64_t planeid = plane->GetPropertyValue("CRTC_ID").value_or(0);
      if (planeid == m_crtc->GetId() || planeid == m_old_crtc->GetId())
      {
        AddProperty(plane.get(), "CRTC_ID", 0);
        AddProperty(plane.get(), "FB_ID", 0);
      }
    }

    // The planes of other outputs (a second monitor) used to be detached here, leaving
    // those outputs lit but black. Keep them a few seconds, so that the notice on their
    // console stays readable, then turn the outputs off (DisableOtherOutputs).
    constexpr auto noticeTime = std::chrono::seconds(10);
    if (HasOtherDevices() ||
        std::ranges::any_of(GetCrtcs(), [this](const auto& crtc)
                            { return crtc.get() != m_crtc &&
                                     crtc->GetPropertyValue("ACTIVE").value_or(0) != 0; }))
    {
      m_otherOutputsOff = std::chrono::steady_clock::now() + noticeTime;
      m_otherOutputsTries = 0; // (Hades: OtherOutputsOffRefused())
      m_offRetry.NewMode();
    }
    m_old_crtc = nullptr;
  }

  if (moving)
  {
    // (the output that Kodi left, on whichever CRTC; the others, with their CRTCs: the one Kodi
    // left when it is another one, and one that a display it moves to was still driven by; and
    // on the CRTC of the move, every plane but the one that shows Kodi, and every output but the
    // one it moves to, that CRTC being one that fed another display (MoveCrtc()), which would
    // show Kodi too: TestOutputMove() asked the driver for the same)
    if (m_moveFrom != m_connector && !leftStays)
      AddProperty(m_moveFrom, "CRTC_ID", 0);
    // (Hades: an output that the user keeps on, as TestOutputMove() found that the driver takes
    // it; as it was where nothing asked, which is no more than the move asks without it)
    DisableOtherOutputs(flags, m_moveKeepMode.value_or(KEEP_OUTPUTS::KeepMode::UNTOUCHED));
    m_moveKeepMode.reset();
    m_moveKeepError = 0;
    m_moveLeftKept = false;
    for (const auto& plane : m_planes)
    {
      if (plane.get() != m_gui_plane && plane.get() != m_video_plane &&
          plane->GetPropertyValue("CRTC_ID").value_or(0) == m_crtc->GetId())
      {
        AddProperty(plane.get(), "CRTC_ID", 0);
        AddProperty(plane.get(), "FB_ID", 0);
      }
    }
    for (const auto& connector : GetConnectors())
    {
      if (connector.get() != m_connector &&
          connector->GetPropertyValue("CRTC_ID").value_or(0) == m_crtc->GetId())
        AddProperty(connector.get(), "CRTC_ID", 0);
    }
    tells = false;
  }

  if (flags & DRM_MODE_ATOMIC_ALLOW_MODESET)
  {
    if (!AddProperty(m_connector, "CRTC_ID", m_crtc->GetCrtcId()))
      return reject();

    modeBlob = CDRMPropertyBlob(m_fd, m_mode, sizeof(*m_mode));
    if (!modeBlob.IsValid())
      return reject();

    if (!AddProperty(m_crtc, "MODE_ID", modeBlob.Get()))
      return reject();
    // Hades: and as long as the request that names it: a request that the driver took is
    // committed again when the test of a later one is refused (FinishRequest())
    m_req->KeepModeBlob(std::move(modeBlob));

    if (!AddProperty(m_crtc, "ACTIVE", m_active ? 1 : 0))
      return reject();

    // Hades: where the kernel marked the link of the connector Bad (link-status, after a link
    // training that failed), this change of mode sets it Good: the kernel asks that of the program
    // that drives the display, and without it the display may still get no pixels after the
    // modeset (LinkStatus.h). Read for a change of mode only; nothing is added where it is Good,
    // where the connector has no such property, or for an output that this turns off.
    if (m_active && m_connector->SupportsProperty(LINK_STATUS::PROPERTY))
    {
      const auto link =
          LINK_STATUS::ValuesOf(m_connector->GetPropertyEnumValue(LINK_STATUS::PROPERTY, "Good"),
                                m_connector->GetPropertyEnumValue(LINK_STATUS::PROPERTY, "Bad"));
      if (LINK_STATUS::CarriesGood(link, m_connector->ReadPropertyValue(LINK_STATUS::PROPERTY)) &&
          AddProperty(m_connector, LINK_STATUS::PROPERTY, link->good))
        CLog::Log(LOGINFO,
                  "Link: the kernel marks the link of {} Bad (link-status): this change of mode "
                  "sets it Good, so that the driver trains the link again",
                  m_connector->GetName());
    }
  }

  // In Direct-To-Plane (dual plane) mode m_gui_plane is the output
  // (gui overlay on top of m_video_plane). In single-plane flip-flop mode
  // FindVideoPlane has made m_video_plane the output and nulled m_gui_plane.
  // Pick whichever is live.
  CDRMPlane* outputPlane = m_gui_plane ? m_gui_plane : m_video_plane;

  if (rendered)
  {
    AddProperty(outputPlane, "FB_ID", fb_id);
    AddProperty(outputPlane, "CRTC_ID", m_crtc->GetCrtcId());
    AddProperty(outputPlane, "SRC_X", 0);
    AddProperty(outputPlane, "SRC_Y", 0);
    AddProperty(outputPlane, "SRC_W", m_width << 16);
    AddProperty(outputPlane, "SRC_H", m_height << 16);
    AddProperty(outputPlane, "CRTC_X", 0);
    AddProperty(outputPlane, "CRTC_Y", 0);
    // Hades: upright for the display, as the buffer is (SetReflectY())
    if (m_reflectSaid && outputPlane->SupportsProperty("rotation"))
      AddProperty(outputPlane, "rotation", PlaneRotation());
    AddProperty(outputPlane, "CRTC_W", m_mode->hdisplay);
    // Frame packing scans out (vdisplay + vtotal) lines - the kernel doubles the
    // CRTC timing - and the framebuffer is sized to match, so cover all of it.
    AddProperty(outputPlane, "CRTC_H", ScanoutHeight());

    if (m_inFenceFd != -1)
    {
      AddProperty(m_crtc, "OUT_FENCE_PTR", reinterpret_cast<uint64_t>(&m_outFenceFd));
      AddProperty(outputPlane, "IN_FENCE_FD", m_inFenceFd);
    }
  }
  //! @todo Reaching out to the window manager and application player
  //! singletons from inside the DRM layer is a layering violation. The
  //! "should the GUI plane be attached this frame" decision is GUI/player
  //! policy and should be computed at the WinSystem caller and passed in
  //! as a parameter on FlipPage. Until that refactor lands, do the lookups
  //! in place to match the surrounding master code pattern.
  else if (m_gui_plane && m_video_plane &&
           !CServiceBroker::GetGUI()->GetWindowManager().HasVisibleControls() &&
           !CServiceBroker::GetAppComponents()
                .GetComponent<CApplicationPlayer>()
                ->HasVisibleOverlay() &&
           !HasQuirk(QUIRK_NEEDSPRIMARY))
  {
    AddProperty(m_gui_plane, "FB_ID", 0);
    AddProperty(m_gui_plane, "CRTC_ID", 0);
  }

  // Hades: an output of this device whose sound is in use now, which Kodi turned off before, is lit
  // again in a commit that changes a mode anyway, never in one of its own: not one of native Dolby
  // Vision (strict), nor a move, nor one whose request could not be made whole
  m_bringingBack.clear();
  if ((flags & DRM_MODE_ATOMIC_ALLOW_MODESET) && !strict && !moving && !m_propertyFailure &&
      !m_soundBringBack.empty())
    BringBack(flags);

  if (CServiceBroker::GetLogging().CanLogComponent(LOGWINDOWING))
    m_req->LogAtomicRequest();

  if (strict && m_propertyFailure)
  {
    LogDVFailure("property-assembly", EINVAL);
    return reject();
  }
  // (Hades: nor a move that would go out without a part of it)
  if (moving && m_propertyFailure)
  {
    moved(false, EINVAL);
    return reject();
  }

  // Hades: a commit of native output that changes nothing but the picture is made without its test
  // (CDVFrameTest), but for the first ones after a modeset of it, whose tests are timed
  const bool modeset = (flags & DRM_MODE_ATOMIC_ALLOW_MODESET) != 0;
  const bool frame = strict && !modeset;
  int ret = 0;
  // A tunnel frame with new levels changes more than its framebuffer.
  const bool testLight = frame && std::any_of(m_soft.begin(), m_soft.end(), [this](const auto& p)
  {
    return p.object == m_connector && p.name == "HDR_OUTPUT_METADATA" &&
           m_req->Value(m_connector, p.name.c_str()) == p.value;
  });
  if (m_dvFrameTest.Tests(strict, modeset) || testLight)
  {
    const auto testStart = std::chrono::steady_clock::now();
    ret = drmModeAtomicCommit(m_fd, m_req->Get(), flags | DRM_MODE_ATOMIC_TEST_ONLY, nullptr);
    if (frame)
    {
      const double ms =
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - testStart)
              .count();
      m_dvFrameIoctls.tested++;
      m_dvFrameIoctls.testSumMs += ms;
      m_dvFrameIoctls.testMaxMs = std::max(m_dvFrameIoctls.testMaxMs, ms);
    }
  }
  else
    m_dvFrameIoctls.untested++;
  // Test the same picture and dynamic packet with the previous content light levels
  // before blaming HDR10+. Some drivers require a modeset even for those two values.
  if (ret < 0 && (!strict || testLight) && m_connector && !m_soft.empty())
    for (const auto& soft : m_soft)
      if (soft.name == "HDR_OUTPUT_METADATA" && soft.object == m_connector &&
          m_req->Value(m_connector, soft.name.c_str()) == soft.value &&
          m_req->AddProperty(m_connector, soft.name.c_str(), soft.instead))
      {
        ret = drmModeAtomicCommit(m_fd, m_req->Get(), flags | DRM_MODE_ATOMIC_TEST_ONLY, nullptr);
        break;
      }
  // Hades: an HDR10+ InfoFrame that the driver refuses takes nothing else of the request with it:
  // the request is tested again without it (CHDR10PlusOutput::Without())
  // (and HDMI VRR left off for it, CHdmiVrrOff: both go, so that the request is what it would be
  // without them)
  if (ret < 0 && !strict && m_connector)
  {
    const int error = errno;
    const auto without =
        CHDR10PlusOutput::Without(m_req->Value(m_connector, CHDR10PlusOutput::PROPERTY));
    const auto withoutVrrOff =
        CHdmiVrrOff::Without(m_req->Value(m_connector, CHdmiVrrOff::PROPERTY));
    // (and the modes of videos kept on HDMI FRL, FrlKeep.h: the link as the driver chooses it)
    const auto withoutFrlKeep =
        FRL_KEEP::Without(m_req->Value(m_connector, FRL_KEEP::PROPERTY));
    bool again = false;
    if (without && m_req->AddProperty(m_connector, CHDR10PlusOutput::PROPERTY, *without))
    {
      m_hdr10PlusTestError = error;
      again = true;
    }
    if (withoutVrrOff && m_req->AddProperty(m_connector, CHdmiVrrOff::PROPERTY, *withoutVrrOff))
      again = true;
    if (withoutFrlKeep &&
        m_req->AddProperty(m_connector, FRL_KEEP::PROPERTY, *withoutFrlKeep))
    {
      again = true;
      CLog::LogF(LOGWARNING,
                 "HDMI FRL: the driver refused the test of a change of mode with {} 1 ({}): "
                 "it is tested again with the link as the driver chooses it",
                 FRL_KEEP::PROPERTY, strerror(error));
    }
    if (again)
    {
      CLog::LogF(LOGDEBUG, "test commit failed: ({}) - testing it again without {}{}{}",
                 strerror(error), without ? CHDR10PlusOutput::PROPERTY : "",
                 withoutVrrOff ? (without ? " and HDMI VRR off" : "HDMI VRR off") : "",
                 withoutFrlKeep ? " and the link kept on FRL" : "");
      ret = drmModeAtomicCommit(m_fd, m_req->Get(), flags | DRM_MODE_ATOMIC_TEST_ONLY, nullptr);
    }
  }
  // Hades: the properties of the user's choice that the request carries (the colour format, the
  // depth of the link) that the driver refuses go out as they were: the request is tested again
  // with
  // what they were (a mode that the driver cannot carry as chosen is still a mode)
  if (ret < 0 && !strict && !m_soft.empty())
  {
    const int error = errno;
    std::vector<std::pair<std::string, uint64_t>> tried;
    for (const auto& soft : m_soft)
      if (m_req->Value(soft.object, soft.name.c_str()) == soft.value &&
          m_req->AddProperty(soft.object, soft.name.c_str(), soft.instead))
        tried.emplace_back(soft.name, soft.value);
    if (!tried.empty())
    {
      CLog::LogF(LOGDEBUG,
                 "test commit failed: ({}) - testing it again without the choices of the user",
                 strerror(error));
      ret = drmModeAtomicCommit(m_fd, m_req->Get(), flags | DRM_MODE_ATOMIC_TEST_ONLY, nullptr);
      if (ret >= 0)
        m_softRefused.insert(m_softRefused.end(), tried.begin(), tried.end());
    }
  }
  if (ret < 0)
  {
    if (strict)
    {
      const int error = errno;
      KeepDVRefused();
      LogDVFailure(flags & DRM_MODE_ATOMIC_NONBLOCK ? "atomic-test-not-waiting" : "atomic-test",
                   error);
      return reject();
    }
    if (moving)
    {
      moved(false, errno);
      return reject();
    }
    const int refused = errno; // (Hades)
    // Hades: a change to a mode with HDMI 3D frame packing that the driver refuses is followed by the
    // 3D layout that comes next (CWinSystemGbm::CheckStereoOutput()): a warning that says so, not an
    // error (FALLBACK_FRAME::FramePackingRefusal()); every other refused test as before
    const bool framePacking = FALLBACK_FRAME::FramePackingRefusal(
        modeset, m_mode && STEREO::LayoutOf(m_mode->flags) == STEREO::Layout::FRAME_PACKING);
    if (framePacking)
      CLog::LogF(LOGWARNING,
                 "test commit of the change to the frame-packed mode {}x{} failed: ({}) - the "
                 "request before it is the one that goes out, and Kodi takes the 3D layout that "
                 "comes next (the kernel log says why the driver refused it, in its lines \"Hades: "
                 "HDMI 3D frame packing refused\")",
                 m_mode->hdisplay, m_mode->vdisplay, strerror(refused));
    else
      CLog::LogF(LOGERROR,
                 "test commit failed: ({}) - falling back to last successful atomic "
                 "request",
                 strerror(refused));
    // (Hades: the outputs that it turned off stay on: asked for again later)
    if (othersOff)
      OtherOutputsOffRefused(refused);
    // Hades: a change of mode refused while the outputs that Kodi does not use are still lit for the
    // notice on them (noticeTime above): they may hold what the mode needs of the display engine (a
    // head, its bandwidth: 2560x1440 at 360 Hz takes two heads of an RTX 40, with DSC), and until
    // they go off the output keeps the mode the console left, in which the interface drawn for the
    // new one is cut (1024x768 where the display gave no EDID as the PC started). They go off with
    // the next commit (CommitDue()), with the mode, not when the notice ends.
    else if ((flags & DRM_MODE_ATOMIC_ALLOW_MODESET) && m_otherOutputsOff &&
             *m_otherOutputsOff > std::chrono::steady_clock::now())
    {
      m_otherOutputsOff = std::chrono::steady_clock::now();
      CLog::LogF(LOGINFO,
                 "the driver refused a change of mode of {} while the outputs that Kodi does not "
                 "use are on for the notice on them: they are turned off with the next commit, "
                 "not when the notice ends, as they may hold what the mode needs",
                 m_connector ? m_connector->GetName() : "the output");
    }
    // (Hades: ... and those that it lit again stay off: BringBack())
    if (!m_bringingBack.empty())
      CLog::LogF(LOGWARNING,
                 "the change of mode that lit {} again for the sound in use was refused ({}): it "
                 "stays off; its sound comes back when Kodi starts again",
                 StringUtils::Join(m_bringingBack, ", "), strerror(refused));
    m_bringingBack.clear();

    m_flipRefused = m_flipRefused || tells;
    m_flipDropped = m_flipDropped || m_active;
    m_lastCommitRefused = true; // (Hades: what this request carried does not go out)
    fellBack = true; // (Hades: ... nor the mode it carried: CCommittedMode)
    // Hades: what the driver refused, to be asked again with another buffer (RefusedForBuffer())
    if (tells)
    {
      m_refusedTest.reset(drmModeAtomicDuplicate(m_req->Get()));
      m_refusedFlags = flags;
    }
    auto oldRequest = m_atomicRequestQueue.front().get();
    CDRMAtomicRequest::LogAtomicDiff(m_req, oldRequest, framePacking ? LOGWARNING : LOGERROR);
    // Hades: where the refused request changes the colour tag of the output to BT.2020, kodi.log
    // says whether that tag is what the driver refused (TellBt2020Refused())
    TellBt2020Refused(refused, flags);
    m_req = oldRequest;

    // Hades: ... where its plane can show the frame's buffer: one that is smaller than what it shows
    // of a buffer (a frame of a mode that it does not set) the kernel refuses ("No space left on
    // device"), and that commit is not made (FALLBACK_FRAME::GoesOut())
    if (rendered)
    {
      std::optional<FALLBACK_FRAME::Source> source;
      const auto value = [&](const char* name)
      {
        const std::optional<uint64_t> asked = m_req->Value(outputPlane, name);
        return asked ? asked : outputPlane->GetPropertyValue(name);
      };
      if (const auto w = value("SRC_W"), h = value("SRC_H"); w && h)
        source =
            FALLBACK_FRAME::Source{value("SRC_X").value_or(0), value("SRC_Y").value_or(0), *w, *h};
      std::optional<std::pair<uint32_t, uint32_t>> size;
      if (drmModeFBPtr info = drmModeGetFB(m_fd, static_cast<uint32_t>(fb_id)))
      {
        size = std::make_pair(info->width, info->height);
        drmModeFreeFB(info);
      }
      if (!FALLBACK_FRAME::GoesOut(source, size))
      {
        notMade = true;
        CLog::LogF(framePacking ? LOGINFO : LOGWARNING,
                   "the request before it cannot show this frame (its plane shows {}x{} of a "
                   "buffer, the frame's buffer is {}x{}): it is not committed, as the driver "
                   "would refuse it; the screen keeps what it shows",
                   source->w >> 16, source->h >> 16, size->first, size->second);
      }
    }

    // update the old atomic request with the new fb id to avoid tearing
    if (rendered && !notMade)
    {
      AddProperty(outputPlane, "FB_ID", fb_id);
      // Hades: with the rotation of that buffer (SetReflectY())
      if (m_reflectSaid && outputPlane->SupportsProperty("rotation"))
        AddProperty(outputPlane, "rotation", PlaneRotation());
    }
    // Hades: ... and with the fences of the frame: those it names are of its own commit, its
    // in-fence closed since (FenceFallback())
    const bool fenced = rendered && !notMade && m_inFenceFd != -1;
    FenceFallback(*m_req, static_cast<CDRMObject*>(outputPlane), static_cast<CDRMObject*>(m_crtc),
                  fenced ? std::optional<std::pair<uint64_t, uint64_t>>(
                               {static_cast<uint64_t>(m_inFenceFd),
                                reinterpret_cast<uint64_t>(&m_outFenceFd)})
                         : std::nullopt,
                  [this](CDRMObject* object, const char* name, uint64_t value)
                  { AddProperty(object, name, value); });
  }

  // Hades: over which link the output goes before a change of mode, where nvidia-drm says it
  // (NV_OUTPUT_LINK), for the line of the change in the log (CModesetReport)
  const bool reportsLink =
      modeset && m_connector && m_connector->SupportsProperty("NV_OUTPUT_LINK");
  const std::optional<uint64_t> linkBefore =
      reportsLink ? m_connector->ReadPropertyValue("NV_OUTPUT_LINK") : std::nullopt;
  // Hades: a change of mode from TMDS to HDMI FRL goes out in two commits, the output off first
  // (FrlModeChange.h); not where the test of this request was refused and the one before it goes
  // out in its place, which changes no mode
  if (reportsLink && !fellBack &&
      FRL_MODE_CHANGE::OffFirst(linkBefore, m_mode ? m_mode->clock : 0, m_active, moving))
    CommitOutputOffFirst(linkBefore);
  const auto commitStart = std::chrono::steady_clock::now();
  // Hades: (a request before that cannot show the frame is not made: what the kernel answers it)
  if (notMade)
  {
    ret = -1;
    errno = ENOSPC;
  }
  else
    ret = drmModeAtomicCommit(m_fd, m_req->Get(), flags, nullptr);
  // Hades: how long a commit that changes the mode took, for the report of a slow pass of the GUI
  if (modeset)
    CModeChangeTime::Add(commitStart);
  // Hades: ... and one line for each change of mode that nvidia-drm took: how long its commit took
  // and over which link the output went before it and goes now (CModesetReport)
  if (reportsLink && ret == 0)
  {
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - commitStart)
            .count();
    const std::optional<uint64_t> linkAfter = m_connector->ReadPropertyValue("NV_OUTPUT_LINK");
    const double hz =
        (m_mode && m_mode->htotal && m_mode->vtotal)
            ? m_mode->clock * 1000.0 / (static_cast<double>(m_mode->htotal) * m_mode->vtotal)
            : 0.0;
    const bool slow = CModesetReport::Slow(ms);
    // Hades: ... and how soon after the change of mode before it, where that was less than 10 s
    // ago: two in a row reach the display while it still sets itself up for the first (the LG C5
    // sends its hot-plug about 2.3 s after each), as at the end of native Dolby Vision on
    // an LG C5, after which the TV stayed black
    std::string after;
    if (m_lastModesetAt)
    {
      const auto since =
          std::chrono::duration_cast<std::chrono::milliseconds>(commitStart - *m_lastModesetAt);
      if (since < std::chrono::seconds(10))
        after = StringUtils::Format("; {} ms after the change of mode before it", since.count());
    }
    CLog::Log(slow ? LOGWARNING : LOGINFO,
              "Change of mode on {} to {}x{} @ {:.3f} Hz{}: the driver took its commit in {:.0f} "
              "ms; the output went over {} and goes over {} now{}{}",
              m_connector->GetName(), m_mode ? m_mode->hdisplay : 0, m_mode ? m_mode->vdisplay : 0,
              hz, m_active ? "" : " (output off)", ms, CModesetReport::LinkText(linkBefore),
              CModesetReport::LinkText(linkAfter), after,
              slow ? " (slow: nvidia-drm waits up to 3 s for the flip of a commit, and NVIDIA's "
                     "driver up to 3 s for the display engine to finish a mode set; the kernel "
                     "log says what they did, in its lines \"Hades: head\")"
                   : "");
  }
  // Hades: (the time of a commit that does not wait for its flip is the time of the ioctl; one that
  // waits takes the rest of the refresh)
  if (frame && (flags & DRM_MODE_ATOMIC_NONBLOCK))
  {
    const int error = errno;
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - commitStart)
            .count();
    m_dvFrameIoctls.quick++;
    m_dvFrameIoctls.quickSumMs += ms;
    m_dvFrameIoctls.quickMaxMs = std::max(m_dvFrameIoctls.quickMaxMs, ms);
    errno = error;
  }
  if (ret < 0)
  {
    const int error = errno;
    if (strict)
    {
      KeepDVRefused();
      LogDVFailure(
          flags & DRM_MODE_ATOMIC_NONBLOCK ? "atomic-commit-not-waiting" : "atomic-commit", error);
    }
    else if (moving)
    {
      moved(false, error);
    }
    else
    {
      // Hades: (a commit not made is said where it is not: above)
      if (!notMade)
        CLog::LogF(LOGERROR, "atomic commit failed: {}", strerror(error));
      // (Hades: the outputs that it turned off stay on: asked for again later)
      if (othersOff)
        OtherOutputsOffRefused(error);
      // (Hades: ... and those that it lit again stay off: BringBack())
      if (!m_bringingBack.empty())
        CLog::LogF(LOGWARNING,
                   "the change of mode that lit {} again for the sound in use was refused ({}): "
                   "it stays off; its sound comes back when Kodi starts again",
                   StringUtils::Join(m_bringingBack, ", "), strerror(error));
      m_bringingBack.clear();
      // not when the driver was only busy with the commit before this one
      if (error != EBUSY && tells)
      {
        m_flipRefused = true;
        m_refusedTest.reset(); // (Hades: its test passed: nothing to ask again)
      }
      m_flipDropped = m_flipDropped || m_active;
    }
    return reject();
  }
  if (strict && (!m_dvCommitReported || m_dvFailures.Count()))
  {
    CLog::Log(LOGDEBUG, "DVBridge: atomic output accepted connector={} previous_failures={}",
              m_connector ? m_connector->GetId() : 0, m_dvFailures.Count());
    m_dvCommitReported = true;
    m_dvFailures.Reset();
    // Hades: what the driver said of the refusals before it no longer holds
    ClearDVRefused();
  }
  if (moving)
  {
    CLog::LogF(LOGINFO, "the driver took the move from {} to {}", m_moveFrom->GetName(),
               m_connector->GetName());
    moved(true, 0);
  }
  // Hades: the outputs that this commit lit again for the sound in use (BringBack())
  if (!m_bringingBack.empty())
    CLog::LogF(LOGINFO, "{} lit again, for the sound in use, with this change of mode",
               StringUtils::Join(m_bringingBack, ", "));
  m_bringingBack.clear();
  // Hades: the request assembled with a modeset carried the selected mode in MODE_ID; the one
  // before it, which a refused test fell back to, left the mode as it was
  m_committedMode.Accepted((flags & DRM_MODE_ATOMIC_ALLOW_MODESET) != 0 && !fellBack, m_mode);
  // Hades: ... a 48 Hz mode made for a video is on the output ("Try 48 Hz on this display"),
  // whichever commit carried it (one that a change of mode was held for, too)
  if ((flags & DRM_MODE_ATOMIC_ALLOW_MODESET) != 0 && !fellBack)
    DoubledModeShown(true);
  // Hades: when a change of mode went out (FRL_MODE_CHANGE::Fallback())
  if (modeset && !fellBack)
    m_lastModesetAt = std::chrono::steady_clock::now();
  NoteRefresh(flags, rendered);
  m_dvFrameTest.Accepted(strict, modeset);
  // Hades: a colour tag went out: a later refusal of the BT.2020 one is told again
  if (!fellBack && m_req->Value(m_connector, "Colorspace"))
    m_bt2020RefusalSaid = false;
  FinishRequest(true);
  return true;
}

CDRMAtomic::~CDRMAtomic()
{
  if (m_refreshFence >= 0)
    close(m_refreshFence);
}

void CDRMAtomic::NoteRefresh(int flags, bool rendered)
{
  if (m_refreshFence >= 0)
  {
    ReadRefreshFence();
    if (m_refreshFence >= 0)
      close(std::exchange(m_refreshFence, -1));
  }
  if (flags & DRM_MODE_ATOMIC_ALLOW_MODESET)
    m_refreshGrid.Lost();
  else if (rendered && !(flags & DRM_MODE_ATOMIC_NONBLOCK))
    m_refreshGrid.Refreshed(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count(),
                            RefreshPeriodNs());
  else if (rendered && m_outFenceFd >= 0)
    m_refreshFence = fcntl(m_outFenceFd, F_DUPFD_CLOEXEC, 0);
}

void CDRMAtomic::ReadRefreshFence()
{
  if (m_refreshFence < 0)
    return;
  struct pollfd waited = {m_refreshFence, POLLIN, 0};
  if (poll(&waited, 1, 0) <= 0)
    return;
  struct sync_fence_info fence = {};
  struct sync_file_info info = {};
  info.num_fences = 1;
  info.sync_fence_info = static_cast<__u64>(reinterpret_cast<uintptr_t>(&fence));
  // (status 1: signalled; an error is below 0)
  if ((waited.revents & POLLIN) && ioctl(m_refreshFence, SYNC_IOC_FILE_INFO, &info) == 0 &&
      info.num_fences == 1 && fence.status == 1)
    m_refreshGrid.Refreshed(static_cast<int64_t>(fence.timestamp_ns), RefreshPeriodNs());
  close(std::exchange(m_refreshFence, -1));
}

int64_t CDRMAtomic::RefreshPeriodNs() const
{
  return m_mode && m_mode->clock && m_mode->htotal && m_mode->vtotal
             ? static_cast<int64_t>(1e9 * m_mode->htotal * m_mode->vtotal /
                                    (m_mode->clock * 1000.0))
             : 0;
}

void CDRMAtomic::TellBt2020Refused(int refused, int flags)
{
  if (!m_connector || m_bt2020RefusalSaid)
    return;
  const std::optional<uint64_t> bt2020 =
      m_connector->GetPropertyEnumValue("Colorspace", "BT2020_RGB");
  const std::optional<uint64_t> asked = m_req->Value(m_connector, "Colorspace");
  const std::optional<uint64_t> now = m_connector->ReadPropertyValue("Colorspace");
  if (!bt2020 || asked != bt2020 || now == bt2020)
    return;
  m_bt2020RefusalSaid = true;
  // The same request with the tag that the output has now, tested only, on a copy: nothing changes
  // on the display, and the refused request stays as it was. A property that a request names twice
  // goes with the value it was added with last (drmModeAtomicCommit()).
  const uint64_t instead =
      now ? *now : m_connector->GetPropertyEnumValue("Colorspace", "Default").value_or(0);
  const uint32_t property = m_connector->GetPropertyId("Colorspace");
  std::unique_ptr<drmModeAtomicReq, AtomicReqFree> copy(drmModeAtomicDuplicate(m_req->Get()));
  std::optional<bool> takenWithout;
  if (copy && property &&
      drmModeAtomicAddProperty(copy.get(), m_connector->GetId(), property, instead) >= 0)
    takenWithout =
        drmModeAtomicCommit(m_fd, copy.get(), flags | DRM_MODE_ATOMIC_TEST_ONLY, nullptr) == 0;
  CLog::LogF(
      LOGWARNING,
      "the driver refused a request that changes the colour tag of {} to BT.2020 (Colorspace "
      "BT2020_RGB, for HDR or for SDR video in BT.2020 colours) ({}): {}. The request before "
      "it goes out in its place, and the output keeps the tag {}",
      m_connector->GetName(), strerror(refused),
      !takenWithout ? "whether that tag is the cause could not be tested"
      : *takenWithout
          ? "the same request with the tag that the output has now is taken, so the BT.2020 "
            "tag is the cause"
          : "the same request with the tag that the output has now is refused too, so the "
            "cause is something else in it",
      m_connector->GetPropertyEnumName("Colorspace", instead).value_or(std::to_string(instead)));
}

void CDRMAtomic::CommitOutputOffFirst(std::optional<uint64_t> linkBefore)
{
  const double hz = (m_mode && m_mode->htotal && m_mode->vtotal)
                        ? m_mode->clock * 1000.0 /
                              (static_cast<double>(m_mode->htotal) * m_mode->vtotal)
                        : 0.0;
  const std::string name = m_connector ? m_connector->GetName() : "none";
  CDRMAtomicRequest off;
  if (!m_crtc || !off.AddProperty(m_crtc, "ACTIVE", 0))
  {
    CLog::Log(LOGWARNING,
              "Change of mode on {} to {}x{} @ {:.3f} Hz over HDMI FRL: the output could not be "
              "asked to go off first; the change of mode goes out in one commit",
              name, m_mode ? m_mode->hdisplay : 0, m_mode ? m_mode->vdisplay : 0, hz);
    return;
  }
  const auto start = std::chrono::steady_clock::now();
  const int ret = drmModeAtomicCommit(m_fd, off.Get(), DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr);
  const int error = errno;
  const double ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  if (ret != 0)
  {
    CLog::Log(LOGWARNING,
              "Change of mode on {} to {}x{} @ {:.3f} Hz over HDMI FRL: the driver refused to turn "
              "the output off first ({}, {:.0f} ms); the change of mode goes out in one commit, as "
              "before",
              name, m_mode ? m_mode->hdisplay : 0, m_mode ? m_mode->vdisplay : 0, hz,
              strerror(error), ms);
    return;
  }
  off.CacheProperties();
  CLog::Log(LOGINFO,
            "Change of mode on {} from {} to {}x{} @ {:.3f} Hz, which goes over HDMI FRL: the "
            "output turned off first, in a commit of its own that took {:.0f} ms; the new mode "
            "goes out in the next one (the head starts over FRL from an output that is off: "
            "FrlModeChange.h)",
            name, CModesetReport::LinkText(linkBefore), m_mode ? m_mode->hdisplay : 0,
            m_mode ? m_mode->vdisplay : 0, hz, ms);
}

CDRMAtomic::OtherOutputsOff CDRMAtomic::AddOtherOutputsOff(const AddFunction& add,
                                                           const CDRMCrtc* except,
                                                           const CDRMConnector* exceptConnector,
                                                           const CDRMConnector* leaving,
                                                           KEEP_OUTPUTS::KeepMode mode,
                                                           bool leavingKept) const
{
  using KEEP_OUTPUTS::KeepMode;
  OtherOutputsOff result;
  for (const auto& crtc : GetCrtcs())
  {
    if (crtc.get() == except || crtc->GetPropertyValue("ACTIVE").value_or(0) == 0)
      continue;
    const uint64_t id = crtc->GetId();

    // Hades: an output that the user keeps on (hades-keep-outputs) stays lit, for the sound of a
    // receiver or a sound bar on it, which needs the output on: with nothing on it, black, which
    // is how Kodi left its unused outputs before this build turned them off; or, where the driver
    // does not take that, as it was. Its CRTC, mode and connector are not touched. (Hades: so does
    // the output that Kodi leaves in a move, only black: KEEP_OUTPUTS::LeftOutputStays().)
    std::vector<std::string> kept;
    std::string leftOff;
    if (KeepsAnyOutputOn() || leavingKept)
    {
      for (const auto& connector : GetConnectors())
      {
        if (connector.get() == exceptConnector ||
            connector->GetPropertyValue("CRTC_ID").value_or(0) != id)
          continue;
        if (connector.get() == leaving)
        {
          if (KEEP_OUTPUTS::LeftOutputStays(leavingKept, true, mode))
            kept.emplace_back(connector->GetName());
          else if (leavingKept)
            leftOff = connector->GetName();
          continue;
        }
        if (KeepsOutputOn(GetNode(), connector->GetName()))
          kept.emplace_back(connector->GetName());
      }
    }
    if (!leftOff.empty() && (kept.empty() || mode == KeepMode::OFF))
      result.leftOff = leftOff;
    if (!kept.empty() && mode != KeepMode::OFF)
    {
      if (mode == KeepMode::DETACHED)
      {
        for (const auto& plane : m_planes)
        {
          if (plane->GetPropertyValue("CRTC_ID").value_or(0) == id)
          {
            add(plane.get(), "CRTC_ID", 0);
            add(plane.get(), "FB_ID", 0);
            result.changes = true;
          }
        }
      }
      result.kept.insert(result.kept.end(), kept.begin(), kept.end());
      continue;
    }
    // Hades: one CRTC at a time where the driver refused them all at once (COutputsOffRetry)
    const auto verdict = m_offAllAtOnce
                             ? KEEP_OUTPUTS::COutputsOffRetry::Verdict::TAKE
                             : m_offRetry.Consider(static_cast<uint32_t>(id), result.off);
    if (verdict == KEEP_OUTPUTS::COutputsOffRetry::Verdict::SKIP)
      continue;
    if (verdict == KEEP_OUTPUTS::COutputsOffRetry::Verdict::LEAVE_FOR_NEXT)
    {
      result.more = true;
      continue;
    }
    result.onlyCrtc = static_cast<uint32_t>(id);
    result.keptOff.insert(result.keptOff.end(), kept.begin(), kept.end());

    for (const auto& plane : m_planes)
    {
      if (plane->GetPropertyValue("CRTC_ID").value_or(0) == id)
      {
        add(plane.get(), "CRTC_ID", 0);
        add(plane.get(), "FB_ID", 0);
      }
    }
    for (const auto& connector : GetConnectors())
    {
      if (connector.get() != exceptConnector &&
          connector->GetPropertyValue("CRTC_ID").value_or(0) == id)
      {
        add(connector.get(), "CRTC_ID", 0);
        result.offOutputs.emplace_back(connector->GetName(), crtc.get());
      }
    }
    add(crtc.get(), "ACTIVE", 0);
    add(crtc.get(), "MODE_ID", 0);
    result.off++;
    result.changes = true;
  }
  return result;
}

bool CDRMAtomic::DisableOtherOutputs(int& flags, std::optional<KEEP_OUTPUTS::KeepMode> mode)
{
  using KEEP_OUTPUTS::KeepMode;
  const AddFunction nothing = [](CDRMObject*, const char*, uint64_t) {};
  // (Hades: in the commit of a move, the output that Kodi leaves goes off as it always did; and
  // what the driver said of the last way it did not take, there as TestOutputMove() heard it)
  const bool inMove = mode.has_value();
  m_offAllAtOnce = inMove;
  const CDRMConnector* leaving = inMove ? m_moveFrom : nullptr;
  int refusedError = inMove ? m_moveKeepError : 0;

  // Hades: where an output is kept on, how it can be left is asked of the driver first, in a
  // request of its own, so that a way that the driver does not take neither goes out with the
  // frame nor keeps the other outputs on (KEEP_OUTPUTS::KeepMode). Without one, the request is
  // what it always was, and is asked with the frame.
  if (!mode)
  {
    if (AddOtherOutputsOff(nothing, m_crtc, m_connector, nullptr, KeepMode::UNTOUCHED).kept.empty())
      mode = KeepMode::OFF;
    else
    {
      mode = KEEP_OUTPUTS::FirstTaken(
          HasQuirk(QUIRK_NEEDSPRIMARY),
          [this, &refusedError](KeepMode way)
          {
            CDRMAtomicRequest request;
            bool made = true;
            const OtherOutputsOff asked = AddOtherOutputsOff(
                [&request, &made](CDRMObject* object, const char* name, uint64_t value)
                { made = request.AddProperty(object, name, value) && made; }, m_crtc, m_connector,
                nullptr, way);
            if (!made)
            {
              refusedError = EINVAL;
              return false;
            }
            if (!asked.changes)
              return true;
            if (drmModeAtomicCommit(m_fd, request.Get(),
                                    DRM_MODE_ATOMIC_TEST_ONLY |
                                        (asked.off > 0 ? DRM_MODE_ATOMIC_ALLOW_MODESET : 0),
                                    nullptr) == 0)
              return true;
            refusedError = errno;
            return false;
          });
      if (!mode)
      {
        // (the other outputs are asked again later: nothing of it goes out with this frame)
        const OtherOutputsOff all =
            AddOtherOutputsOff(nothing, m_crtc, m_connector, nullptr, KeepMode::OFF);
        CLog::LogF(LOGWARNING,
                   "the driver refused turning off {} output(s) not used by Kodi, also with {} "
                   "kept on for its sound ({}; {})",
                   all.off, StringUtils::Join(all.keptOff, ", "), KeptBy(GetNode(), all.keptOff),
                   strerror(refusedError));
        OtherOutputsOffRefused(refusedError);
        return false;
      }
    }
  }

  const OtherOutputsOff done =
      AddOtherOutputsOff([this](CDRMObject* object, const char* name, uint64_t value)
                         { AddProperty(object, name, value); }, m_crtc, m_connector, leaving, *mode,
                         inMove && m_moveLeftKept);
  // Hades: one at a time, the next one is asked for soon after this one (a refusal of it says so)
  if (!inMove)
  {
    m_offRetry.Built(done.onlyCrtc, done.more);
    if (m_offRetry.MoreToFollow() && done.off > 0)
      m_otherOutputsOff = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  }
  // Hades: the CRTC and the mode of each output that goes off, for when its sound is in use later
  // (BringBack()); the blob of the mode is there until this commit is taken
  for (const auto& [name, crtc] : done.offOutputs)
  {
    OffOutput& off = m_offOutputs[name];
    off = {};
    off.crtcId = crtc->GetCrtcId();
    const uint64_t blobId = crtc->GetPropertyValue("MODE_ID").value_or(0);
    if (drmModePropertyBlobPtr blob =
            blobId ? drmModeGetPropertyBlob(m_fd, static_cast<uint32_t>(blobId)) : nullptr)
    {
      if (blob->length == sizeof(drmModeModeInfo))
      {
        std::memcpy(&off.mode, blob->data, sizeof(drmModeModeInfo));
        off.hasMode = true;
      }
      drmModeFreePropertyBlob(blob);
    }
  }
  if (done.off > 0)
  {
    flags |= DRM_MODE_ATOMIC_ALLOW_MODESET;
    CLog::LogF(LOGINFO, "turning off {} output(s) not used by Kodi", done.off);
  }
  if (done.changes)
    flags &= ~DRM_MODE_ATOMIC_NONBLOCK;
  LogKeptOutputs(done, *mode, refusedError);
  // Hades: the output that Kodi leaves in a move, kept on for its sound, that goes off all the same:
  // lit again later, once the move is taken (BringBack())
  m_moveLeftOff = nullptr;
  if (inMove && m_moveFrom && m_moveFrom != m_connector &&
      KeepsOutputOn(GetNode(), m_moveFrom->GetName()) &&
      !KEEP_OUTPUTS::LeftOutputStays(m_moveLeftKept, true, *mode))
    m_moveLeftOff = m_moveFrom;
  return done.changes;
}

void CDRMAtomic::LogKeptOutputs(const OtherOutputsOff& done,
                                KEEP_OUTPUTS::KeepMode mode,
                                int refusedError)
{
  using KEEP_OUTPUTS::KeepMode;
  std::string text;
  if (!done.kept.empty())
  {
    const std::string names = StringUtils::Join(done.kept, ", ");
    // (Hades: what keeps them on, "hades-keep-outputs" or "the sound in use")
    const std::string by = KeptBy(GetNode(), done.kept);
    if (mode == KeepMode::DETACHED)
      text = fmt::format("{} stay(s) on, black, for its sound ({})", names, by);
    else if (HasQuirk(QUIRK_NEEDSPRIMARY))
      text = fmt::format("{} stay(s) on as it was, with what it showed, for its sound "
                         "({}; the driver needs a plane on a CRTC that is on)",
                         names, by);
    else if (refusedError != 0)
      text = fmt::format("{} stay(s) on as it was, with what it showed, for its sound "
                         "({}; the driver did not take it on with nothing on it: {})",
                         names, by, strerror(refusedError));
    else
      text = fmt::format("{} stay(s) on as it was, with what it showed, for its sound ({})", names,
                         by);
  }
  if (!done.keptOff.empty())
    text += fmt::format("{}{} go(es) off although it is kept on for its sound ({}): the driver "
                        "would take turning off the outputs Kodi does not use only with it ({})",
                        text.empty() ? "" : "; ", StringUtils::Join(done.keptOff, ", "),
                        KeptBy(GetNode(), done.keptOff),
                        refusedError != 0 ? strerror(refusedError) : "no other way was asked");
  // (Hades: the output that Kodi leaves in a move, kept on for its sound, stays on black only:
  // KEEP_OUTPUTS::LeftOutputStays())
  if (!done.leftOff.empty())
    text += fmt::format(
        "{}{}, which Kodi leaves, goes off with the move although it is kept on for its sound "
        "({}): {}",
        text.empty() ? "" : "; ", done.leftOff, KeptBy(GetNode(), {done.leftOff}),
        mode == KeepMode::OFF
            ? std::string("the driver would take the move only so (") +
                  (refusedError != 0 ? strerror(refusedError) : "no other way was asked") + ")"
            : (HasQuirk(QUIRK_NEEDSPRIMARY)
                   ? std::string("the driver needs a plane on a CRTC that is on")
                   : std::string("the driver did not take it on with nothing on it (") +
                         (refusedError != 0 ? strerror(refusedError) : "refused") + ")") +
                  ", and as it was it would show the buffer that Kodi showed on it last, which "
                  "Kodi goes on drawing into");
  if (text.empty() || text == m_keptLogged)
    return;
  m_keptLogged = text;
  CLog::LogF(done.keptOff.empty() && done.leftOff.empty() ? LOGINFO : LOGWARNING, "{}", text);
}

// Hades: the outputs that Kodi does not use turned off on nvidia-drm, in a request and a commit of
// their own that name neither Kodi's CRTC nor its connector. Asked for with the frame, as the other
// drivers are (they decide for each CRTC whether it needs a mode set), the output of Kodi was set
// up again with them: nvidia-modeset does a whole mode set of a commit in which one head needs it,
// and takes every head that the commit names as changed (ApplyModeSetConfig(),
// AssignProposedModeSetHwState()). On an LG C5 the link was trained again ten seconds after the
// start of Kodi, with the picture that had just come black for a second time.
void CDRMAtomic::CommitOtherOutputsOff()
{
  CDRMAtomicRequest off;
  int flags = 0;
  bool changes = false;
  {
    // (AddProperty() adds to the request in use: this one, and then the frame's again as it was)
    CDRMAtomicRequest* const frame = std::exchange(m_req, &off);
    const bool frameFailure = m_propertyFailure;
    changes = DisableOtherOutputs(flags);
    m_propertyFailure = frameFailure;
    m_req = frame;
  }
  if (!changes)
    return;
  const auto start = std::chrono::steady_clock::now();
  const int ret = drmModeAtomicCommit(m_fd, off.Get(), flags, nullptr);
  const int error = errno;
  CModeChangeTime::Add(start);
  if (ret != 0)
  {
    OtherOutputsOffRefused(error);
    return;
  }
  off.CacheProperties();
  CLog::LogF(LOGINFO,
             "the outputs not used by Kodi went off in a commit of their own, in {:.0f} ms: the "
             "output of {} is not set up again with them",
             std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
                 .count(),
             m_connector ? m_connector->GetName() : "Kodi");
}

void CDRMAtomic::OtherOutputsOffRefused(int error)
{
  using Next = KEEP_OUTPUTS::COutputsOffRetry::Next;
  constexpr auto later = std::chrono::seconds(10);
  constexpr auto soon = std::chrono::seconds(2);
  const uint32_t alone = m_offRetry.Attempt();
  // (a mode that comes asks again on its own: m_otherOutputsOff is set again with it)
  switch (m_offRetry.Refused())
  {
    case Next::SAME_LATER:
      m_otherOutputsOff = std::chrono::steady_clock::now() + later;
      CLog::LogF(LOGWARNING,
                 "the commit that turns off the outputs not used by Kodi was refused ({}): it is "
                 "asked for again in {} s",
                 strerror(error), later.count());
      break;
    case Next::ONE_BY_ONE:
      m_otherOutputsOff = std::chrono::steady_clock::now() + soon;
      CLog::LogF(LOGWARNING,
                 "the commit that turns off the outputs not used by Kodi was refused again ({}): "
                 "they are turned off one CRTC at a time from now on, so that one that the driver "
                 "refuses does not keep the others on",
                 strerror(error));
      break;
    case Next::NEXT_SOON:
      m_otherOutputsOff = std::chrono::steady_clock::now() + soon;
      CLog::LogF(LOGWARNING,
                 "the driver refused turning off CRTC {} alone ({}): it stays on, and the next "
                 "one is turned off",
                 alone, strerror(error));
      break;
    case Next::LEFT_ON:
    {
      std::string left;
      for (const uint32_t id : m_offRetry.Skipped())
        left += (left.empty() ? "" : ", ") + std::to_string(id);
      CLog::LogF(
          LOGWARNING,
          "the driver refused turning off CRTC {} alone ({}): CRTC(s) {} stay on, the others "
          "that Kodi does not use are off",
          alone, strerror(error), left);
      break;
    }
  }
  // (kept for the log of older lines: how many of these commits were refused since the last mode)
  ++m_otherOutputsTries;
}

void CDRMAtomic::FinishRequest(bool accepted)
{
  if (accepted)
  {
    // Sync the property cache with values the kernel accepted.
    // This must happen after a successful commit so that
    // GetPropertyValue() returns current state (e.g. CRTC_ID=0
    // after Disable()). Without this, stale cached values cause
    // incorrect plane cleanup on subsequent video playback.
    m_req->CacheProperties();
  }
  // Hades: the request that went out stays the one to fall back to, also when it was a fallback
  // itself (FinishAtomicRequest())
  FinishAtomicRequest(m_atomicRequestQueue, m_req, accepted);
  m_soft.clear();
  ++m_requestGeneration;

  if (m_inFenceFd != -1)
  {
    close(m_inFenceFd);
    m_inFenceFd = -1;
  }

  m_atomicRequestQueue.emplace_back(std::make_unique<CDRMAtomicRequest>());
  m_req = m_atomicRequestQueue.back().get();
  m_propertyFailure = false;
}

FloatRefusal CDRMAtomic::RefusedForBuffer(struct gbm_bo* bo)
{
  // Hades: the refused request, and the one it fell back to (the front of the queue, which the
  // driver took), each asked again with bo in place of the buffer of the frame, a modeset allowed
  // (as the commit that would follow with bo allows one), and none of the fences of that commit:
  // its in-fence is closed by now. A property that a request names twice goes with the value it
  // was added with last (drmModeAtomicCommit()).
  auto refused = std::move(m_refusedTest);
  CDRMPlane* plane = m_gui_plane ? m_gui_plane : m_video_plane;
  struct drm_fb* fb = bo ? DrmFbGetFromBo(bo) : nullptr;
  if (!refused || !plane || !fb || !m_crtc || m_atomicRequestQueue.empty())
    return FloatRefusal::UNKNOWN;
  const uint32_t fbProperty = plane->GetPropertyId("FB_ID");
  const uint32_t inFence = plane->GetPropertyId("IN_FENCE_FD");
  const uint32_t outFence = m_crtc->GetPropertyId("OUT_FENCE_PTR");
  const auto ask = [&](drmModeAtomicReqPtr request) -> std::optional<bool>
  {
    std::unique_ptr<drmModeAtomicReq, AtomicReqFree> copy(drmModeAtomicDuplicate(request));
    if (!copy || !fbProperty ||
        drmModeAtomicAddProperty(copy.get(), plane->GetId(), fbProperty, fb->fb_id) < 0 ||
        (inFence &&
         drmModeAtomicAddProperty(copy.get(), plane->GetId(), inFence, static_cast<uint64_t>(-1)) <
             0) ||
        (outFence && drmModeAtomicAddProperty(copy.get(), m_crtc->GetId(), outFence, 0) < 0))
      return std::nullopt;
    const int flags = (m_refusedFlags & ~DRM_MODE_ATOMIC_NONBLOCK) | DRM_MODE_ATOMIC_TEST_ONLY |
                      DRM_MODE_ATOMIC_ALLOW_MODESET;
    return drmModeAtomicCommit(m_fd, copy.get(), flags, nullptr) == 0;
  };
  const auto before = ask(m_atomicRequestQueue.front()->Get());
  const FloatRefusal about =
      JudgeFloatRefusal(before, before == true ? ask(refused.get()) : std::nullopt);
  CLog::LogF(LOGDEBUG, "the refused request with an 8-bit buffer in place of the frame's: {}",
             about == FloatRefusal::BUFFER       ? "taken"
             : about == FloatRefusal::NOT_BUFFER ? "refused too"
                                                 : "not known");
  return about;
}

bool CDRMAtomic::FlipPageTransactional(struct gbm_bo* bo, bool modeset, bool* ahead)
{
  const bool wanted = ahead && *ahead;
  if (ahead)
    *ahead = false;
  if (!bo)
  {
    LogDVFailure("buffer-lock-or-staging", EINVAL);
    FinishRequest(false);
    return false;
  }
  const uint32_t fb = DrmOpaqueFbGetFromBo(bo);
  if (!fb)
  {
    const int error = errno;
    LogDVFailure("framebuffer-import", error ? error : EINVAL);
    FinishRequest(false);
    return false;
  }
  // amdgpu before DCN 3.2 resets every plane of a commit that allows a modeset
  // (should_reset_plane()), a full update that takes a second refresh period.
  int flags = modeset || m_need_modeset ? DRM_MODE_ATOMIC_ALLOW_MODESET : 0;
  if (wanted && !flags)
  {
    flags = DRM_MODE_ATOMIC_NONBLOCK;
    *ahead = true;
  }
  const bool accepted = DrmAtomicCommit(fb, flags, true, false, true);
  if (accepted)
    m_need_modeset = false;
  return accepted;
}

bool CDRMAtomic::TestFramebuffer(struct gbm_bo* bo)
{
  CDRMPlane* plane = m_gui_plane ? m_gui_plane : m_video_plane;
  struct drm_fb* fb = bo ? DrmFbGetFromBo(bo) : nullptr;
  if (!fb || !plane || !m_crtc || !m_mode)
  {
    CLog::LogF(LOGWARNING, "no framebuffer, plane or mode to test with");
    return false;
  }

  // A request of its own with what a flip of this buffer commits. A modeset is allowed, as it is
  // for the first flip of a new surface.
  CDRMAtomicRequest request;
  if (!request.AddProperty(plane, "FB_ID", fb->fb_id) ||
      !request.AddProperty(plane, "CRTC_ID", m_crtc->GetCrtcId()) ||
      !request.AddProperty(plane, "SRC_X", 0) || !request.AddProperty(plane, "SRC_Y", 0) ||
      !request.AddProperty(plane, "SRC_W", static_cast<uint64_t>(m_width) << 16) ||
      !request.AddProperty(plane, "SRC_H", static_cast<uint64_t>(m_height) << 16) ||
      !request.AddProperty(plane, "CRTC_X", 0) || !request.AddProperty(plane, "CRTC_Y", 0) ||
      !request.AddProperty(plane, "CRTC_W", m_mode->hdisplay) ||
      !request.AddProperty(plane, "CRTC_H", ScanoutHeight()) ||
      (m_reflectSaid && plane->SupportsProperty("rotation") &&
       !request.AddProperty(plane, "rotation", PlaneRotation())))
  {
    CLog::LogF(LOGWARNING, "the test request could not be made");
    return false;
  }

  if (drmModeAtomicCommit(m_fd, request.Get(),
                          DRM_MODE_ATOMIC_TEST_ONLY | DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr) < 0)
  {
    CLog::LogF(LOGWARNING, "the driver does not take a framebuffer of format {} on plane {}: {}",
               DRMHELPERS::FourCCToString(fb->format), plane->GetId(), strerror(errno));
    return false;
  }
  return true;
}

std::optional<bool> CDRMAtomic::TestFramePacked(struct gbm_bo* bo, std::string& why)
{
  // Hades: (issue #33, FramePackedOwn.h) only a frame-packed mode of nvidia-drm is asked, and only
  // while the output is meant to be on: a mode that is not lit shows no buffer
  if (!FramePackedByOffsets() || !m_mode)
    return std::nullopt;
  return AskFramePacked(*m_mode, static_cast<uint32_t>(m_width), static_cast<uint32_t>(m_height),
                        bo, why);
}

std::optional<bool> CDRMAtomic::TestFramePackedMode(const drmModeModeInfo& mode,
                                                    struct gbm_bo* bo,
                                                    std::string& why)
{
  // Hades: (the card "3D: frame packing": the plane covers the whole frame of that mode)
  if (STEREO::LayoutOf(mode.flags) != STEREO::Layout::FRAME_PACKING)
    return std::nullopt;
  return AskFramePacked(mode, mode.hdisplay, static_cast<uint32_t>(mode.vdisplay + mode.vtotal), bo,
                        why);
}

std::optional<bool> CDRMAtomic::AskFramePacked(const drmModeModeInfo& asked,
                                               uint32_t srcWidth,
                                               uint32_t srcHeight,
                                               struct gbm_bo* bo,
                                               std::string& why)
{
  CDRMPlane* plane = m_gui_plane ? m_gui_plane : m_video_plane;
  if (!bo || !plane || !m_crtc || !m_connector || !m_active)
    return std::nullopt;
  struct drm_fb* fb = DrmFbGetFromBo(bo);
  if (!fb)
  {
    why = std::string("no framebuffer of the kernel could be made of it: ") + strerror(errno);
    return false;
  }
  CDRMPropertyBlob mode(m_fd, &asked, sizeof(asked));
  if (!mode.IsValid())
    return std::nullopt;

  // What the next commit carries (the request that is being made, which a commit of the mode takes
  // with it: CDRMAtomic::DrmAtomicCommit()), on a copy, with the mode and the buffer as that commit
  // sets them; a property that a request names twice goes with the value it was added with last
  // (drmModeAtomicCommit()). No fence: those are of a commit, not of a test.
  std::unique_ptr<drmModeAtomicReq, AtomicReqFree> request(
      m_req ? drmModeAtomicDuplicate(m_req->Get()) : drmModeAtomicAlloc());
  if (!request)
    return std::nullopt;
  bool made = true;
  const auto add = [&](CDRMObject* object, const char* name, uint64_t value)
  {
    const uint32_t id = object->GetPropertyId(name);
    made = made && id && drmModeAtomicAddProperty(request.get(), object->GetId(), id, value) >= 0;
  };
  add(m_connector, "CRTC_ID", m_crtc->GetCrtcId());
  add(m_crtc, "MODE_ID", mode.Get());
  add(m_crtc, "ACTIVE", 1);
  add(plane, "FB_ID", fb->fb_id);
  add(plane, "CRTC_ID", m_crtc->GetCrtcId());
  add(plane, "SRC_X", 0);
  add(plane, "SRC_Y", 0);
  add(plane, "SRC_W", static_cast<uint64_t>(srcWidth) << 16);
  add(plane, "SRC_H", static_cast<uint64_t>(srcHeight) << 16);
  add(plane, "CRTC_X", 0);
  add(plane, "CRTC_Y", 0);
  add(plane, "CRTC_W", asked.hdisplay);
  // (both eyes and the lines between them: STEREO::ScanoutHeight() of a frame-packed mode)
  add(plane, "CRTC_H", static_cast<uint64_t>(asked.vdisplay) + asked.vtotal);
  if (m_reflectSaid && plane->SupportsProperty("rotation"))
    add(plane, "rotation", PlaneRotation());
  if (plane->SupportsProperty("IN_FENCE_FD"))
    add(plane, "IN_FENCE_FD", static_cast<uint64_t>(-1));
  if (m_crtc->SupportsProperty("OUT_FENCE_PTR"))
    add(m_crtc, "OUT_FENCE_PTR", 0);
  // Hades: (issue #33) the vendor InfoFrames that the commit of this mode empties, emptied here by
  // the same decision: the "no 3D" one that an ended frame packing leaves is on the connector until
  // that commit, which this test comes before
  AddLayoutModeInfoFramesOff(asked,
                             [&](CDRMObject* object, const char* name, uint64_t value)
                             {
                               add(object, name, value);
                               return made;
                             });
  if (!made)
    return std::nullopt;

  if (drmModeAtomicCommit(m_fd, request.get(),
                          DRM_MODE_ATOMIC_TEST_ONLY | DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr) == 0)
    return true;
  why = strerror(errno);
  return false;
}

std::vector<const char*> CDRMAtomic::AddLayoutModeInfoFramesOff(
    const drmModeModeInfo& mode,
    const std::function<bool(CDRMObject*, const char*, uint64_t)>& add) const
{
  std::vector<const char*> emptied;
  if (!m_connector)
    return emptied;
  const bool layoutMode = STEREO::LayoutOf(mode.flags) != STEREO::Layout::NONE;
  const bool nvidiaDrm = m_connector->SupportsProperty(STEREO::NVIDIA_VENDOR_INFOFRAMES[0]);
  for (const char* name : STEREO::NVIDIA_VENDOR_INFOFRAMES)
  {
    if (!m_connector->SupportsProperty(name))
      continue;
    // (what the commit would carry: the request's value, else what the kernel keeps)
    const uint64_t value =
        RequestValue(m_connector, name).value_or(m_connector->GetPropertyValue(name).value_or(0));
    if (STEREO::EmptiedWithMode(layoutMode, nvidiaDrm, value) && add(m_connector, name, 0))
      emptied.push_back(name);
  }
  return emptied;
}

bool CDRMAtomic::TestOutputMove(const OutputMove& move, struct gbm_bo* bo, std::string& why)
{
  struct drm_fb* fb = bo ? DrmFbGetFromBo(bo) : nullptr;
  if (!fb || !move.connector || !move.crtc || !move.plane || !m_connector)
  {
    why = "there is no framebuffer, output, CRTC or plane to ask with";
    return false;
  }
  CDRMPropertyBlob mode(m_fd, &move.mode, sizeof(move.mode));
  if (!mode.IsValid())
  {
    why = "its mode could not be given to the driver";
    return false;
  }

  // What the commit of the move carries (DrmAtomicCommit()), in its order: a property named twice
  // goes with the value it was added with last. (Hades: once for each way of leaving an output that
  // the user keeps on, in the order of KEEP_OUTPUTS::KeepModes(), where there is one: the commit
  // of the move then goes with the first one that the driver takes, as DisableOtherOutputs() is
  // told; a move is never refused for an output kept on, which goes off as it did without the
  // file where the driver takes the move only so.)
  using KEEP_OUTPUTS::KeepMode;
  const auto nothing = [](CDRMObject*, const char*, uint64_t) {};
  // (Hades: the output that Kodi leaves, where it is kept on for its sound and Kodi moves to
  // another CRTC (PlanOutputMove()), is asked black on the CRTC it has: KEEP_OUTPUTS::LeftOutputStays())
  const bool leftKept = move.crtc != m_crtc && KeepsOutputOn(GetNode(), m_connector->GetName());
  const bool keeps = leftKept || !AddOtherOutputsOff(nothing, move.crtc, move.connector,
                                                     m_connector, KeepMode::UNTOUCHED)
                                      .kept.empty();
  m_moveKeepMode.reset();
  m_moveKeepError = 0;
  m_moveLeftKept = false;
  int refused = 0;
  const auto asks = [&](KeepMode way) -> bool
  {
    CDRMAtomicRequest request;
    bool made = true;
    const auto add = [&request, &made](CDRMObject* object, const char* name, uint64_t value)
    { made = made && request.AddProperty(object, name, value); };
    // every other CRTC that is on goes off, with its planes and its outputs (DisableOtherOutputs())
    AddOtherOutputsOff(add, move.crtc, move.connector, m_connector, way, leftKept);
    // the output in use leaves its CRTC (Hades: unless it stays on it, black), and the planes of the
    // CRTC of the move but its own go off, and the outputs that it feeds but the one Kodi moves to
    // (one that fed another display)
    if (!KEEP_OUTPUTS::LeftOutputStays(leftKept, true, way))
      add(m_connector, "CRTC_ID", 0);
    for (const auto& plane : m_planes)
    {
      if (plane.get() != move.plane &&
          plane->GetPropertyValue("CRTC_ID").value_or(0) == move.crtc->GetId())
      {
        add(plane.get(), "CRTC_ID", 0);
        add(plane.get(), "FB_ID", 0);
      }
    }
    for (const auto& connector : GetConnectors())
    {
      if (connector.get() != move.connector &&
          connector->GetPropertyValue("CRTC_ID").value_or(0) == move.crtc->GetId())
        add(connector.get(), "CRTC_ID", 0);
    }
    // the output it moves to, in the mode of its display, and the buffer on its plane
    add(move.connector, "CRTC_ID", move.crtc->GetCrtcId());
    add(move.crtc, "MODE_ID", mode.Get());
    add(move.crtc, "ACTIVE", 1);
    add(move.plane, "FB_ID", fb->fb_id);
    if (m_reflectSaid && move.plane->SupportsProperty("rotation"))
      add(move.plane, "rotation", PlaneRotation());
    add(move.plane, "CRTC_ID", move.crtc->GetCrtcId());
    add(move.plane, "SRC_X", 0);
    add(move.plane, "SRC_Y", 0);
    add(move.plane, "SRC_W", static_cast<uint64_t>(move.width) << 16);
    add(move.plane, "SRC_H", static_cast<uint64_t>(move.height) << 16);
    add(move.plane, "CRTC_X", 0);
    add(move.plane, "CRTC_Y", 0);
    add(move.plane, "CRTC_W", move.mode.hdisplay);
    add(move.plane, "CRTC_H", move.mode.vdisplay);
    if (!made)
    {
      why = "the request could not be made";
      refused = EINVAL;
      return false;
    }

    if (drmModeAtomicCommit(m_fd, request.Get(),
                            DRM_MODE_ATOMIC_TEST_ONLY | DRM_MODE_ATOMIC_ALLOW_MODESET,
                            nullptr) != 0)
    {
      refused = errno;
      why = std::string("the driver would not take it: ") + strerror(refused);
      return false;
    }
    return true;
  };

  if (!keeps)
    return asks(KeepMode::OFF);
  const std::optional<KeepMode> way = KEEP_OUTPUTS::FirstTaken(HasQuirk(QUIRK_NEEDSPRIMARY), asks);
  if (!way)
    return false;
  // (what the driver said of the ways before the one it took, for the log of the move)
  m_moveKeepMode = way;
  m_moveKeepError = refused;
  m_moveLeftKept = leftKept;
  return true;
}

bool CDRMAtomic::FlipPageAlone(struct gbm_bo* bo)
{
  CDRMPlane* plane = m_gui_plane ? m_gui_plane : m_video_plane;
  struct drm_fb* fb = bo ? DrmFbGetFromBo(bo) : nullptr;
  if (!fb || !plane || !m_crtc || !m_mode || !m_active)
    return false;
  // (what every frame sets on the output plane: DrmAtomicCommit())
  CDRMAtomicRequest request;
  if (!request.AddProperty(plane, "FB_ID", fb->fb_id) ||
      !request.AddProperty(plane, "CRTC_ID", m_crtc->GetCrtcId()) ||
      !request.AddProperty(plane, "SRC_X", 0) || !request.AddProperty(plane, "SRC_Y", 0) ||
      !request.AddProperty(plane, "SRC_W", static_cast<uint64_t>(m_width) << 16) ||
      !request.AddProperty(plane, "SRC_H", static_cast<uint64_t>(m_height) << 16) ||
      !request.AddProperty(plane, "CRTC_X", 0) || !request.AddProperty(plane, "CRTC_Y", 0) ||
      !request.AddProperty(plane, "CRTC_W", m_mode->hdisplay) ||
      !request.AddProperty(plane, "CRTC_H", ScanoutHeight()) ||
      (m_reflectSaid && plane->SupportsProperty("rotation") &&
       !request.AddProperty(plane, "rotation", PlaneRotation())))
    return false;
  if (drmModeAtomicCommit(m_fd, request.Get(), 0, nullptr) != 0)
  {
    CLog::LogF(LOGWARNING, "the driver refused a frame alone: {}", strerror(errno));
    return false;
  }
  request.CacheProperties();
  return true;
}

void CDRMAtomic::FlipPage(struct gbm_bo* bo, bool rendered, bool videoLayer, bool async)
{
  struct drm_fb* drm_fb = nullptr;
  uint32_t flags = 0;
  // Hades: ... or a change of mode that the driver refused, asked for again (CModesetRetry). The
  // flag of a pending modeset is cleared as before: what waits for it (ModesetPending(), the
  // frames of native output, FlipPageTransactional()) sees no modeset pending between the retries.
  const auto now = CModesetRetry::Clock::now();
  const bool modeset = CommitsModeset(m_need_modeset, m_active, m_modesetRetry, now);
  // Hades: whether bo goes out (LastBufferTaken()): with an accepted commit, its own or the one before
  // it with this frame (DrmAtomicCommit())
  m_bufferTaken = !rendered;

  if (rendered)
  {
    drm_fb = CDRMUtils::DrmFbGetFromBo(bo);
    if (!drm_fb)
    {
      CLog::LogF(LOGERROR, "Failed to get a new FBO");
      m_flipRefused = m_flipRefused || m_active;
      m_flipDropped = m_flipDropped || m_active;
      m_lastCommitRefused = true; // (Hades)
      m_refusedTest.reset();
      return;
    }

    if (async && !modeset)
      flags |= DRM_MODE_ATOMIC_NONBLOCK;
  }

  if (modeset)
  {
    flags |= DRM_MODE_ATOMIC_ALLOW_MODESET;
    m_need_modeset = false;
    CLog::LogF(LOGDEBUG, "Execute modeset at next commit");
  }

  const bool accepted = DrmAtomicCommit(!drm_fb ? 0 : drm_fb->fb_id, flags, rendered, videoLayer);
  m_bufferTaken = !rendered || accepted;
  if (modeset)
    SettleModeset(accepted, now);
}

bool CDRMAtomic::CommitDue() const
{
  const auto now = std::chrono::steady_clock::now();
  return (m_active && m_modesetRetry.Due(now)) || (m_otherOutputsOff && now >= *m_otherOutputsOff);
}

void CDRMAtomic::SettleModeset(bool accepted, CModesetRetry::Clock::time_point now)
{
  // (an output that is meant to be off shows no mode: nothing to ask for again)
  if (!m_active || !m_mode)
  {
    m_modesetRetry.Forget();
    return;
  }
  const auto outcome = m_modesetRetry.Result(accepted && SelectedModeOnOutput(), now);
  const unsigned int refusals = m_modesetRetry.Refusals();
  switch (outcome)
  {
    case CModesetRetry::Outcome::TAKEN:
      if (refusals)
        CLog::LogF(LOGINFO, "the driver took the mode {}x{} {} Hz after {} refusal(s)",
                   m_mode->hdisplay, m_mode->vdisplay, m_mode->vrefresh, refusals);
      break;
    case CModesetRetry::Outcome::AGAIN:
      if (refusals == 1)
        CLog::LogF(LOGWARNING,
                   "the driver refused the change to the mode {}x{} {} Hz: the output stays in the "
                   "mode it has; the change is asked for again with the next {} frames, then every "
                   "{} s, {} times in all",
                   m_mode->hdisplay, m_mode->vdisplay, m_mode->vrefresh, CModesetRetry::QUICK,
                   CModesetRetry::SPACING.count() / 1000, CModesetRetry::ATTEMPTS);
      break;
    case CModesetRetry::Outcome::GIVEN_UP:
      CLog::LogF(LOGERROR,
                 "the driver refused the change to the mode {}x{} {} Hz {} times: given up, the "
                 "output keeps the mode it has; the display is told as lost and back",
                 m_mode->hdisplay, m_mode->vdisplay, m_mode->vrefresh, refusals);
      m_modesetGivenUp = true;
      break;
    case CModesetRetry::Outcome::NONE:
      break;
  }
  // Hades: what became of a 48 Hz mode made for a video ("Try 48 Hz on this display"): on the
  // output, or refused past the quick retries (a refusal that the next frames take back is none)
  if (outcome == CModesetRetry::Outcome::TAKEN)
    DoubledModeShown(true);
  else if (outcome == CModesetRetry::Outcome::GIVEN_UP ||
           (outcome == CModesetRetry::Outcome::AGAIN && refusals > CModesetRetry::QUICK))
    DoubledModeShown(false);
}

bool CDRMAtomic::InitDrm()
{
  bool opened = CDRMUtils::OpenDrm(true, true);

  // At cold boot a connector's EDID/HPD probe may not have completed, so
  // OpenDrm(true) transiently fails with no connector even though an
  // atomic-capable display is attached. Retry a few times with a short delay,
  // but only when the hardware is atomic capable so a not-yet-ready display is
  // given time to appear. Genuinely non-atomic hardware skips the retry and
  // returns immediately, so a legacy fall-through is never delayed.
  if (!opened && SupportsAtomicModesetting())
  {
    constexpr int maxPasses = 3;
    constexpr auto retryDelay = std::chrono::milliseconds(500);

    for (int pass = 1; !opened && pass < maxPasses; ++pass)
    {
      CLog::LogF(LOGWARNING,
                 "atomic-capable device present but no connector ready, re-scanning ({}/{})", pass,
                 maxPasses);
      std::this_thread::sleep_for(retryDelay);
      opened = CDRMUtils::OpenDrm(true, true);
    }
  }

  if (!opened)
    return false;

  auto ret = drmSetClientCap(m_fd, DRM_CLIENT_CAP_ATOMIC, 1);
  if (ret)
  {
    CLog::LogF(LOGERROR, "no atomic modesetting support: {}", strerror(errno));
    return false;
  }

  m_atomicRequestQueue.emplace_back(std::make_unique<CDRMAtomicRequest>());
  m_req = m_atomicRequestQueue.back().get();

  if (!CDRMUtils::InitDrm())
    return false;

  CLog::LogF(LOGDEBUG, "initialized atomic DRM");

  return true;
}

void CDRMAtomic::DestroyDrm()
{
  // Hades: the black pictures of the outputs lit again for their sound (BringBack()), before the
  // device is closed; the console has the device back when it is
  for (auto& [name, lit] : m_litAgain)
  {
    if (lit.black.fb)
      drmModeRmFB(m_fd, lit.black.fb);
    if (lit.black.handle)
    {
      drm_mode_destroy_dumb destroy{};
      destroy.handle = lit.black.handle;
      drmIoctl(m_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
    }
  }
  m_litAgain.clear();
  m_soundBringBack.clear();
  CDRMUtils::DestroyDrm();
}

bool CDRMAtomic::MakeBlackPicture(BlackPicture& picture, uint32_t width, uint32_t height) const
{
  drm_mode_create_dumb create{};
  create.width = width;
  create.height = height;
  create.bpp = 32;
  if (drmIoctl(m_fd, DRM_IOCTL_MODE_CREATE_DUMB, &create) != 0)
    return false;
  const auto destroy = [this, &create]
  {
    drm_mode_destroy_dumb d{};
    d.handle = create.handle;
    drmIoctl(m_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &d);
  };
  // (black: XRGB8888 of zeros, written here rather than taken from the driver)
  drm_mode_map_dumb map{};
  map.handle = create.handle;
  if (drmIoctl(m_fd, DRM_IOCTL_MODE_MAP_DUMB, &map) != 0)
  {
    destroy();
    return false;
  }
  void* pixels = mmap(nullptr, create.size, PROT_WRITE, MAP_SHARED, m_fd, map.offset);
  if (pixels == MAP_FAILED)
  {
    destroy();
    return false;
  }
  std::memset(pixels, 0, create.size);
  munmap(pixels, create.size);
  uint32_t handles[4] = {create.handle, 0, 0, 0};
  uint32_t pitches[4] = {create.pitch, 0, 0, 0};
  uint32_t offsets[4] = {0, 0, 0, 0};
  uint32_t fb = 0;
  if (drmModeAddFB2(m_fd, width, height, DRM_FORMAT_XRGB8888, handles, pitches, offsets, &fb, 0) !=
      0)
  {
    destroy();
    return false;
  }
  picture.handle = create.handle;
  picture.fb = fb;
  picture.size = create.size;
  return true;
}

bool CDRMAtomic::BringBack(int flags)
{
  using KEEP_OUTPUTS::BringBackResult;
  using KEEP_OUTPUTS::BringBackWay;
  std::vector<std::string> pending;
  pending.swap(m_soundBringBack); // (what is to be asked again goes back in)
  for (const std::string& name : pending)
  {
    const auto it = std::ranges::find_if(GetConnectors(),
                                         [&name](const auto& c) { return c->GetName() == name; });
    CDRMConnector* connector = it != GetConnectors().end() ? it->get() : nullptr;
    if (!connector || connector == m_connector)
      continue;
    if (connector->GetPropertyValue("CRTC_ID").value_or(0) != 0)
    {
      CLog::LogF(LOGINFO, "{} drives a CRTC again: nothing to light for the sound in use", name);
      continue;
    }
    if (!connector->IsConnected())
    {
      CLog::LogF(LOGINFO, "{}: nothing is connected to it now: it is not lit again", name);
      continue;
    }

    // its mode: the one it had when Kodi turned it off, else the one its display prefers (of its
    // modes without a 3D layout), else the largest (PlanOutputMove())
    drmModeModeInfo mode{};
    bool hasMode = false;
    const auto off = m_offOutputs.find(name);
    if (off != m_offOutputs.end() && off->second.hasMode)
    {
      mode = off->second.mode;
      hasMode = true;
    }
    for (int i = 0, area = 0; !hasMode && i < connector->GetModesCount(); i++)
    {
      const drmModeModeInfo* m = connector->GetModeForIndex(i);
      if (m->flags & DRM_MODE_FLAG_3D_MASK)
        continue;
      if (m->type & DRM_MODE_TYPE_PREFERRED || m->hdisplay * m->vdisplay > area)
      {
        mode = *m;
        area = m->hdisplay * m->vdisplay;
        if (m->type & DRM_MODE_TYPE_PREFERRED)
          hasMode = true;
      }
    }
    if (!hasMode && mode.hdisplay == 0)
    {
      CLog::LogF(LOGWARNING, "{}: its display has no mode: it is not lit again", name);
      continue;
    }

    // its CRTC: the one it had, where that is free, else a free one that can drive it
    uint32_t possible = 0;
    const std::vector<uint32_t> encoders = connector->GetEncoderIds();
    for (const auto& encoder : GetEncoders())
    {
      if (std::ranges::find(encoders, encoder->GetEncoderId()) != encoders.end())
        possible |= encoder->GetPossibleCrtcsMask();
    }
    uint32_t busy = 0;
    int had = -1;
    const auto& crtcs = GetCrtcs();
    for (std::size_t i = 0; i < crtcs.size() && i < 32; ++i)
    {
      const uint64_t id = crtcs[i]->GetId();
      const bool named = std::ranges::any_of(GetConnectors(), [id](const auto& c)
                                             { return c->GetPropertyValue("CRTC_ID") == id; }) ||
                         m_req->Value(crtcs[i].get(), "ACTIVE").value_or(0) != 0;
      if (crtcs[i]->GetPropertyValue("ACTIVE").value_or(0) != 0 || named)
        busy |= uint32_t{1} << i;
      if (off != m_offOutputs.end() && crtcs[i]->GetCrtcId() == off->second.crtcId)
        had = static_cast<int>(i);
    }
    const int at = KEEP_OUTPUTS::BringBackCrtc(
        possible, busy, had, static_cast<int>(m_crtc->GetOffset()), static_cast<int>(crtcs.size()));
    if (at < 0)
    {
      CLog::LogF(LOGWARNING,
                 "{} carries the sound in use, but no CRTC that is off can drive it: it stays off; "
                 "its sound comes back when Kodi starts again",
                 name);
      continue;
    }
    CDRMCrtc* crtc = crtcs[at].get();
    LitAgain& lit = m_litAgain[name];
    // (the blob of an earlier try lives on: a request that the driver took may name it)
    if (lit.mode.IsValid())
      lit.before.push_back(std::move(lit.mode));
    lit.mode = CDRMPropertyBlob(m_fd, &mode, sizeof(mode));
    if (!lit.mode.IsValid())
    {
      CLog::LogF(LOGWARNING, "{}: its mode could not be given to the driver: it stays off", name);
      continue;
    }

    using Property = std::tuple<CDRMObject*, const char*, uint64_t>;
    std::optional<std::vector<Property>> taken;
    std::string how;
    int error = 0;
    for (const BringBackWay way : KEEP_OUTPUTS::BringBackWays(HasQuirk(QUIRK_NEEDSPRIMARY)))
    {
      std::vector<Property> properties{{connector, "CRTC_ID", crtc->GetCrtcId()},
                                       {crtc, "MODE_ID", lit.mode.Get()},
                                       {crtc, "ACTIVE", 1}};
      if (way == BringBackWay::BLACK_PICTURE)
      {
        // a primary plane of that CRTC that shows nothing now, and a black picture of the size of
        // the mode, made once
        CDRMPlane* plane = nullptr;
        for (const auto& p : m_planes)
        {
          if (p.get() == m_gui_plane || p.get() == m_video_plane ||
              p->GetPropertyValue("CRTC_ID").value_or(0) != 0)
            continue;
          if (p->Check(mode.hdisplay, mode.vdisplay, DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR,
                       crtc, PLANE_TYPE_PRIMARY) ||
              p->Check(mode.hdisplay, mode.vdisplay, DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_INVALID,
                       crtc, PLANE_TYPE_PRIMARY))
          {
            plane = p.get();
            break;
          }
        }
        if (!plane)
        {
          how = "no primary plane of its CRTC is free";
          continue;
        }
        if (!lit.black.fb && !MakeBlackPicture(lit.black, mode.hdisplay, mode.vdisplay))
        {
          how = "no black picture could be made for it";
          continue;
        }
        properties.insert(properties.end(), {{plane, "FB_ID", lit.black.fb},
                                             {plane, "CRTC_ID", crtc->GetCrtcId()},
                                             {plane, "SRC_X", 0},
                                             {plane, "SRC_Y", 0},
                                             {plane, "SRC_W", uint64_t{mode.hdisplay} << 16},
                                             {plane, "SRC_H", uint64_t{mode.vdisplay} << 16},
                                             {plane, "CRTC_X", 0},
                                             {plane, "CRTC_Y", 0},
                                             {plane, "CRTC_W", mode.hdisplay},
                                             {plane, "CRTC_H", mode.vdisplay}});
      }

      // the whole commit with it, asked first (TEST_ONLY)
      drmModeAtomicReqPtr test = drmModeAtomicDuplicate(m_req->Get());
      bool made = test != nullptr;
      for (const auto& [object, property, value] : properties)
      {
        const uint32_t id = object->GetPropertyId(property);
        made = made && id != 0 && drmModeAtomicAddProperty(test, object->GetId(), id, value) >= 0;
      }
      const bool ok = made && drmModeAtomicCommit(m_fd, test,
                                                  flags | DRM_MODE_ATOMIC_TEST_ONLY |
                                                      DRM_MODE_ATOMIC_ALLOW_MODESET,
                                                  nullptr) == 0;
      error = made ? errno : EINVAL;
      if (test)
        drmModeAtomicFree(test);
      if (ok)
      {
        taken = std::move(properties);
        how = way == BringBackWay::BLACK ? "black, with nothing on it"
                                         : "black, with a black picture of its own";
        break;
      }
      how = std::string("the driver would not take it ") +
            (way == BringBackWay::BLACK ? "with nothing on it" : "with a black picture") + " (" +
            strerror(error) + ")";
    }

    const bool without =
        !taken &&
        drmModeAtomicCommit(m_fd, m_req->Get(), flags | DRM_MODE_ATOMIC_TEST_ONLY, nullptr) == 0;
    switch (KEEP_OUTPUTS::BringBackVerdict(taken.has_value(), without))
    {
      case BringBackResult::TAKEN:
        for (const auto& [object, property, value] : *taken)
          AddProperty(object, property, value);
        m_bringingBack.push_back(name);
        CLog::LogF(LOGINFO,
                   "{} carries the sound in use: it is lit again in this change of mode, on CRTC "
                   "{} in {}x{} @ {} Hz, {}",
                   name, crtc->GetCrtcId(), mode.hdisplay, mode.vdisplay, mode.vrefresh, how);
        break;
      case BringBackResult::REFUSED:
        CLog::LogF(LOGWARNING,
                   "{} carries the sound in use, but the driver takes this change of mode only "
                   "without it lit again ({}): it stays off; its sound comes back when Kodi starts "
                   "again",
                   name, how);
        break;
      case BringBackResult::LATER:
        // (the driver does not take this commit even without it: nothing is known of it)
        m_soundBringBack.push_back(name);
        CLog::LogF(LOGDEBUG, "{}: the commit is refused on its own: asked with the next one", name);
        break;
    }
  }
  return !m_bringingBack.empty();
}

bool CDRMAtomic::SupportsAtomicModesetting()
{
  int numDevices = drmGetDevices2(0, nullptr, 0);
  if (numDevices <= 0)
    return false;

  std::vector<drmDevicePtr> devices(numDevices);
  if (drmGetDevices2(0, devices.data(), devices.size()) < 0)
    return false;

  bool atomic = false;
  for (const auto device : devices)
  {
    if (!(device->available_nodes & 1 << DRM_NODE_PRIMARY))
      continue;

    int fd = open(device->nodes[DRM_NODE_PRIMARY], O_RDWR | O_CLOEXEC);
    if (fd < 0)
      continue;

    // The atomic client cap is a device property gated on the driver's atomic
    // support, not on any connector, so testing it needs only the fd.
    if (drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1) == 0)
      atomic = true;

    close(fd);

    if (atomic)
      break;
  }

  drmFreeDevices(devices.data(), devices.size());
  return atomic;
}

std::optional<bool> CDRMAtomic::SelectedModeOnCrtc() const
{
  if (!m_crtc || !m_mode)
    return std::nullopt;
  const auto active = m_crtc->ReadPropertyValue("ACTIVE");
  const auto blobId = m_crtc->ReadPropertyValue("MODE_ID");
  if (!active || !blobId)
    return std::nullopt;
  if (*active == 0 || *blobId == 0)
    return false;
  drmModePropertyBlobPtr blob = drmModeGetPropertyBlob(m_fd, static_cast<uint32_t>(*blobId));
  if (!blob)
    return std::nullopt;
  std::optional<bool> same;
  if (blob->data && blob->length >= sizeof(drmModeModeInfo))
    same = CCommittedMode<drmModeModeInfo>::SameTiming(
        *static_cast<const drmModeModeInfo*>(blob->data), *m_mode);
  drmModeFreePropertyBlob(blob);
  return same;
}

bool CDRMAtomic::SetVideoMode(const RESOLUTION_INFO& res, struct gbm_bo* bo)
{
  m_need_modeset = true;
  m_modesetRetry.Asked(); // (Hades)

  return true;
}

bool CDRMAtomic::SetActive(bool active)
{
  m_need_modeset = true;
  m_modesetRetry.Asked(); // (Hades)
  m_active = active;

  return true;
}

bool CDRMAtomic::TryFrameLight(uint64_t value, uint64_t instead)
{
  // Even a strict transport can keep the old levels. Do not set m_propertyFailure
  // on a failed addition, and never replace a mandatory property of this request.
  constexpr auto name = "HDR_OUTPUT_METADATA";
  if (!m_connector || !m_req || !value || !instead || value == instead || !IsActive() ||
      ModesetPending() || m_connector->GetPropertyValue(name) != instead ||
      m_req->Value(m_connector, name) || !m_req->AddProperty(m_connector, name, value))
    return false;
  m_soft.push_back({m_connector, name, value, instead});
  return true;
}

bool CDRMAtomic::TryHDR10Plus(uint64_t value)
{
  // The send is optional. Clearing a stale packet and restoring a fenced
  // transaction still use AddProperty and retain their full failure semantics.
  return m_connector && m_req && value &&
         m_req->AddProperty(m_connector, CHDR10PlusOutput::PROPERTY, value);
}

bool CDRMAtomic::AddSoftProperty(CDRMObject* object,
                                 const char* name,
                                 uint64_t value,
                                 uint64_t instead)
{
  if (!AddProperty(object, name, value))
    return false;
  if (value == instead)
    return true;
  m_soft.push_back({object, name, value, instead});
  return true;
}

bool CDRMAtomic::AddProperty(CDRMObject* object, const char* name, uint64_t value)
{
  const bool added = object && m_req && m_req->AddProperty(object, name, value);
  m_propertyFailure |= !added;
  return added;
}

CDRMAtomic::CDRMAtomicRequest::CDRMAtomicRequest() : m_atomicRequest(drmModeAtomicAlloc())
{
}

bool CDRMAtomic::CDRMAtomicRequest::AddProperty(CDRMObject* object,
                                                const char* name,
                                                uint64_t value)
{
  uint32_t propertyId = object->GetPropertyId(name);
  if (propertyId == 0)
    return false;

  int ret = drmModeAtomicAddProperty(m_atomicRequest.get(), object->GetId(), propertyId, value);
  if (ret < 0)
    return false;

  m_atomicRequestItems[object][propertyId] = value;
  return true;
}

std::vector<CDRMObject*> CDRMAtomic::CDRMAtomicRequest::Naming(const char* name) const
{
  std::vector<CDRMObject*> objects;
  for (const auto& [object, properties] : m_atomicRequestItems)
  {
    const uint32_t propertyId = object->GetPropertyId(name);
    if (propertyId != 0 && properties.contains(propertyId))
      objects.push_back(object);
  }
  return objects;
}

std::optional<uint64_t> CDRMAtomic::CDRMAtomicRequest::Value(CDRMObject* object,
                                                            const char* name) const
{
  const uint32_t propertyId = object ? object->GetPropertyId(name) : 0;
  const auto properties = m_atomicRequestItems.find(object);
  if (propertyId == 0 || properties == m_atomicRequestItems.end())
    return std::nullopt;
  const auto value = properties->second.find(propertyId);
  if (value == properties->second.end())
    return std::nullopt;
  return value->second;
}

void CDRMAtomic::CDRMAtomicRequest::CacheProperties()
{
  for (const auto& [object, properties] : m_atomicRequestItems)
  {
    for (const auto& [propertyId, value] : properties)
    {
      object->CachePropertyValue(propertyId, value);
    }
  }
}

void CDRMAtomic::CDRMAtomicRequest::LogAtomicDiff(CDRMAtomicRequest* current,
                                                  CDRMAtomicRequest* old,
                                                  int logLevel)
{
  std::map<CDRMObject*, std::map<uint32_t, uint64_t>> atomicDiff;

  for (const auto& object : current->m_atomicRequestItems)
  {
    auto sameObject = old->m_atomicRequestItems.find(object.first);
    if (sameObject != old->m_atomicRequestItems.end())
    {
      std::map<uint32_t, uint64_t> propertyDiff;

      std::ranges::set_difference(current->m_atomicRequestItems[object.first],
                                  old->m_atomicRequestItems[object.first],
                                  std::inserter(propertyDiff, propertyDiff.begin()));

      atomicDiff[object.first] = propertyDiff;
    }
    else
    {
      atomicDiff[object.first] = current->m_atomicRequestItems[object.first];
    }
  }

  CLog::LogF(LOGDEBUG, "DRM Atomic Request Diff:");

  LogAtomicRequest(static_cast<uint8_t>(logLevel), atomicDiff);
}

void CDRMAtomic::CDRMAtomicRequest::LogAtomicRequest()
{
  CLog::LogF(LOGDEBUG, "DRM Atomic Request:");
  LogAtomicRequest(LOGDEBUG, m_atomicRequestItems);
}

void CDRMAtomic::CDRMAtomicRequest::LogAtomicRequest(
    uint8_t logLevel, std::map<CDRMObject*, std::map<uint32_t, uint64_t>>& atomicRequestItems)
{
  std::string message;
  for (const auto& object : atomicRequestItems)
  {
    message.append("\nObject: " + object.first->GetTypeName() +
                   "\tID: " + std::to_string(object.first->GetId()));
    for (const auto& property : object.second)
      message.append("\n  Property: " + object.first->GetPropertyName(property.first) +
                     "\tID: " + std::to_string(property.first) +
                     "\tValue: " + std::to_string(property.second));
  }

  CLog::LogF(logLevel, "{}", message);
}

void CDRMAtomic::CDRMAtomicRequest::DrmModeAtomicReqDeleter::operator()(drmModeAtomicReqPtr p) const
{
  drmModeAtomicFree(p);
};
