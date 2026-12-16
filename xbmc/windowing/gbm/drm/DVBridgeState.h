/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include "DRMObject.h"
#include <string>
#include <utility>
#include <vector>

namespace KODI::WINDOWING::GBM
{
class CDRMAtomic;
class CDRMConnector;

class CDVBridgeState
{
public:
  //! Dolby Vision output backends, told apart by the connector's DRM properties.
  enum class Backend
  {
    NONE,
    //! A kernel driver with the dvbridge connector property DVBRIDGE_DV_STANDARD_LAB (i915/xe
    //! with CroqueMr's fork patches, amdgpu with the Hades patch): the kernel builds the Dolby
    //! VSIF and the AVI InfoFrame and rejects any scanout that is not bit exact.
    KERNEL,
    //! nvidia-drm 615.71.09 or later with the "max bpc" property, on HDMI: user space supplies
    //! the Dolby VSIF through NV_HDMI_VSIF_METADATA, and the scanout is kept bit exact by
    //! neutral colour settings, 8 bpc and no dithering.
    NVIDIA,
  };
  static Backend GetBackend(CDRMConnector& connector);
  //! Hades: the backend of the connector can send Dolby Vision Low-Latency over its tunnel (the
  //! kernel: DVBRIDGE_DV_LOW_LATENCY_LAB, linux-9975 to 9977; nvidia-drm: NV_HDMI_DV_LOW_LATENCY,
  //! nvidia-open-kernel-modules-9030)
  static bool SupportsLowLatency(CDRMConnector& connector);
  //! A Kodi that ended during native output (killed or crashed) leaves the transport set on the
  //! connector: stage its reset for the first modeset of this session.
  static void ClearLeftover(CDRMAtomic& drm);

  //! \param ownVsif (nvidia-drm) the blob of an HDMI vendor InfoFrame that Kodi gave the driver
  //!        itself and that says nothing of the picture (its 3D output: the end of a 3D layout),
  //!        or 0. The only one that may be on the connector; it is not put back afterwards.
  //! \param lowLatency Hades: the tunnel carries Dolby Vision Low-Latency (SupportsLowLatency()):
  //!        the kernel or the module says so in the InfoFrames, the metadata of the frames is none
  bool Capture(CDRMAtomic& drm, uint64_t ownVsif = 0, bool lowLatency = false);
  bool Stage(CDRMAtomic& drm, bool restore);
  void Restored()
  {
    m_saved.clear();
    m_owner = nullptr;
    m_transportLive = false;
    m_backend = Backend::NONE;
    m_lowLatency = false;
    m_restartNotice = true;
    m_linkFromScratch = false;
    m_entryRestart = true;
    m_entryNotice = true;
  }
  bool Captured() const { return !m_saved.empty(); }
  //! Hades: why the last Capture() did not capture the output (what the output lacks, or what
  //! stands in the way), for the log; empty after one that did
  const std::string& CaptureFailure() const { return m_captureFailure; }
  //! The backend of the captured output (NONE when nothing is captured).
  Backend CapturedBackend() const { return m_backend; }
  //! Hades: the captured output sends Dolby Vision Low-Latency
  bool CapturedLowLatency() const { return Captured() && m_lowLatency; }
  //! True once per capture, so that a refused restart of the output, retried once a second while
  //! the display refuses it, is logged as a warning only once.
  bool TakeRestartNotice() { return std::exchange(m_restartNotice, false); }
  //! The transport has been committed once since the capture: the output already has the
  //! transport properties, so the next transport frames change only the framebuffer.
  bool TransportLive() const { return m_transportLive; }
  void SetTransportLive() { m_transportLive = true; }
  //! Hades: the captured output brings its link up from scratch for native output (nvidia-drm on a
  //! dual-mode DisplayPort connector: NVIDIA_DUAL_MODE::LinkFromScratch()): the transport enters
  //! only in the mode on the output, with the head turned off and on
  bool CapturedLinkFromScratch() const { return Captured() && m_linkFromScratch; }
  //! ... true once per capture: the entry that turns the head off and on is tried once, and a
  //! refusal of it leaves the next frames to the entry in place
  bool TakeEntryRestart() { return std::exchange(m_entryRestart, false); }
  //! ... true once per capture, for the log of an entry that waits for the mode
  bool TakeEntryNotice() { return std::exchange(m_entryNotice, false); }

private:
  struct Property
  {
    CDRMObject* object;
    std::string name;
    uint64_t original;
    uint64_t transport;
    CDRMPropertyBlob blob;
    CDRMPropertyBlob transportBlob;
  };
  std::vector<Property> m_saved;
  CDRMAtomic* m_owner = nullptr;
  bool m_transportLive = false;
  Backend m_backend = Backend::NONE;
  bool m_restartNotice = true;
  std::string m_captureFailure;
  bool m_lowLatency = false;
  bool m_linkFromScratch = false; //!< Hades: see CapturedLinkFromScratch()
  bool m_entryRestart = true;
  bool m_entryNotice = true;
};
}
