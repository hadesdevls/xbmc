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
  //! A Kodi that ended during native output (killed or crashed) leaves the transport set on the
  //! connector: stage its reset for the first modeset of this session.
  static void ClearLeftover(CDRMAtomic& drm);

  //! \param ownVsif (nvidia-drm) the blob of an HDMI vendor InfoFrame that Kodi gave the driver
  //!        itself and that says nothing of the picture (its 3D output: the end of a 3D layout),
  //!        or 0. The only one that may be on the connector; it is not put back afterwards.
  bool Capture(CDRMAtomic& drm, uint64_t ownVsif = 0);
  bool Stage(CDRMAtomic& drm, bool restore);
  void Restored()
  {
    m_saved.clear();
    m_owner = nullptr;
    m_transportLive = false;
    m_backend = Backend::NONE;
    m_restartNotice = true;
  }
  bool Captured() const { return !m_saved.empty(); }
  //! Hades: why the last Capture() did not capture the output (what the output lacks, or what
  //! stands in the way), for the log; empty after one that did
  const std::string& CaptureFailure() const { return m_captureFailure; }
  //! The backend of the captured output (NONE when nothing is captured).
  Backend CapturedBackend() const { return m_backend; }
  //! True once per capture, so that a refused restart of the output, retried once a second while
  //! the display refuses it, is logged as a warning only once.
  bool TakeRestartNotice() { return std::exchange(m_restartNotice, false); }
  //! The transport has been committed once since the capture: the output already has the
  //! transport properties, so the next transport frames change only the framebuffer.
  bool TransportLive() const { return m_transportLive; }
  void SetTransportLive() { m_transportLive = true; }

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
};
}
