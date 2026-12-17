/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include "DRMObject.h"
#include "DVConverter.h"
#include "DVHdmi14b.h"

#include <array>
#include <optional>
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
  //! Hades: the setting of Dolby Vision through the converter of the board
  //! (videoscreen.hadesdvconverter), as the window system latched it when the video started:
  //! GetBackend() follows it
  static void SetConverterUse(DV_CONVERTER::Use use);
  //! Hades: what DV_CONVERTER::Decide() says of this connector (read from the kernel now)
  static DV_CONVERTER::Offer ConverterOffer(CDRMConnector& connector);
  //! Hades: DVBRIDGE_DV_CONVERTER of a DisplayPort connector that has it (nothing otherwise)
  static std::optional<uint64_t> ConverterVerdict(CDRMConnector& connector);
  //! Hades: the backend of the connector can send Dolby Vision Low-Latency over its tunnel (the
  //! kernel: DVBRIDGE_DV_LOW_LATENCY_LAB, linux-9975 to 9977; nvidia-drm: NV_HDMI_DV_LOW_LATENCY,
  //! nvidia-open-kernel-modules-9030)
  static bool SupportsLowLatency(CDRMConnector& connector);
  //! Hades: the connector can send HDR as YCbCr 4:2:2 at 12 bits over its tunnel (the kernel:
  //! DVBRIDGE_HDR10_TUNNEL_LAB, linux-9999-x1-tunnel; i915 and amdgpu: not nvidia-drm)
  static bool SupportsHdr10Tunnel(CDRMConnector& connector);
  //! Hades: ... and the older signalling, the HDMI 1.4b vendor InfoFrame (DVHdmi14b.h; the kernel:
  //! DVBRIDGE_DV_HDMI14B_LAB; nvidia-drm: NV_HDMI_DV_HDMI14B, nvidia-open-kernel-modules-9045 and
  //! nvidia-legacy-open-9058)
  static bool SupportsHdmi14b(CDRMConnector& connector);
  //! Hades: the HDMI_VIC of a mode, which that InfoFrame names (DV_HDMI14B::HdmiVic())
  static unsigned int Hdmi14bVic(const drmModeModeInfo& mode);
  //! A Kodi that ended during native output (killed or crashed) leaves the transport set on the
  //! connector: stage its reset for the first modeset of this session.
  static void ClearLeftover(CDRMAtomic& drm);

  //! \param ownVsif (nvidia-drm) the blob of an HDMI vendor InfoFrame that Kodi gave the driver
  //!        itself and that says nothing of the picture (its 3D output: the end of a 3D layout),
  //!        or 0. The only one that may be on the connector; it is not put back afterwards.
  //! \param lowLatency Hades: the tunnel carries Dolby Vision Low-Latency (SupportsLowLatency()):
  //!        the kernel or the module says so in the InfoFrames, the metadata of the frames is none
  //! \param hdmi14b Hades: the tunnel is signalled with the HDMI 1.4b vendor InfoFrame
  //!        (SupportsHdmi14b()): the kernel makes it for the mode of each commit; for nvidia-drm it
  //!        is made here, and again by Stage() for the mode of a commit that changes it. Never with
  //!        lowLatency.
  //! \param hdr10Tunnel Hades: the tunnel carries HDR (HDR10, HLG, HDR10+) as YCbCr 4:2:2 at 12
  //! bits
  //!        (SupportsHdr10Tunnel()): no Dolby VSIF, and the HDR metadata of the stream is the
  //!        output's,
  //!        as Kodi sets it: it is not captured, and not set to 0. Never with lowLatency or
  //!        hdmi14b.
  bool Capture(CDRMAtomic& drm,
               uint64_t ownVsif = 0,
               bool lowLatency = false,
               bool hdmi14b = false,
               bool hdr10Tunnel = false);
  bool Stage(CDRMAtomic& drm, bool restore);
  void Restored()
  {
    m_saved.clear();
    m_owner = nullptr;
    m_transportLive = false;
    m_backend = Backend::NONE;
    m_lowLatency = false;
    m_hdr10Tunnel = false;
    m_hdmi14b = false;
    m_hdmi14bVic = -1;
    for (auto& blob : m_hdmi14bVsif)
      blob.Reset();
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
  //! Hades: the captured output sends HDR over the tunnel (Capture(): hdr10Tunnel), not Dolby
  //! Vision
  bool CapturedHdr10Tunnel() const { return Captured() && m_hdr10Tunnel; }
  //! Hades: the captured output signals Dolby Vision with the HDMI 1.4b vendor InfoFrame
  bool CapturedHdmi14b() const { return Captured() && m_hdmi14b; }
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
  bool m_hdr10Tunnel = false;
  //! Hades: the HDMI 1.4b vendor InfoFrame (Capture(): hdmi14b); on nvidia-drm, its blob for each
  //! HDMI_VIC that a mode of this capture has had (kept while it is captured: a commit refused
  //! after a change of mode goes back to the blob of before), and the HDMI_VIC of the one staged
  //! last (-1: none)
  bool m_hdmi14b = false;
  std::array<CDRMPropertyBlob, DV_HDMI14B::HDMI_VICS> m_hdmi14bVsif;
  int m_hdmi14bVic = -1;
  //! ... the transport value of NV_HDMI_VSIF_METADATA for the mode that the commit sets (the mode
  //! selected): false when its blob could not be made
  bool UseHdmi14bVsif(CDRMAtomic& drm);
  bool m_linkFromScratch = false; //!< Hades: see CapturedLinkFromScratch()
  bool m_entryRestart = true;
  bool m_entryNotice = true;
};
}
