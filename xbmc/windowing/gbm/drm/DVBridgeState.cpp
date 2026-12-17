/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "DVBridgeState.h"

#include "DRMAtomic.h"
#include "DRMConnector.h"
#include "NvidiaDualMode.h"
#include "windowing/gbm/HDR10PlusOutput.h"
#include "windowing/gbm/HdmiVrrOff.h"
#include "windowing/gbm/OutputFormat.h"

#include <atomic>
#include <cstdint>
#include <string>

using namespace KODI::WINDOWING::GBM;

namespace
{
// Dolby VSIF payload: IEEE OUI 00-D0-46 followed by 24 content bytes with only the Dolby
// Vision signal bit set (no low latency, backlight, auxiliary or L11 data). These are the
// bytes the Intel backend's kernel packs (hdmi_dolby_vendor_infoframe_pack); nvidia-drm adds
// the InfoFrame header (type 0x81, version 1, length 27) and the checksum.
constexpr uint8_t DOLBY_VSIF_PAYLOAD[27] = {0x46, 0xD0, 0x00, 0x02};
// Hades: ... and with the low-latency bit as well, for Dolby Vision Low-Latency (what the Amlogic HDMI
// transmitter sends for it, hdmitx_set_vsif_pkt()); nvidia-drm takes it only with
// NV_HDMI_DV_LOW_LATENCY, and NVKMS then sends the AVI InfoFrame of YCbCr 4:2:2 with it
constexpr uint8_t DOLBY_VSIF_PAYLOAD_LOW_LATENCY[27] = {0x46, 0xD0, 0x00, 0x03};

// 1.0 in the S31.32 fixed point of NV_PLANE_DEGAMMA_MULTIPLIER and NV_CRTC_REGAMMA_DIVISOR.
constexpr uint64_t NV_S31_32_ONE = uint64_t{1} << 32;
} // namespace

namespace
{
std::atomic<int> g_converterUse{0};
} // namespace

void CDVBridgeState::SetConverterUse(DV_CONVERTER::Use use)
{
  g_converterUse = static_cast<int>(use);
}

std::optional<uint64_t> CDVBridgeState::ConverterVerdict(CDRMConnector& connector)
{
  if (connector.GetType() != "DP" || !connector.SupportsProperty(DV_CONVERTER::PROPERTY))
    return std::nullopt;
  // (read from the kernel: detect writes it when the display is found, after the connector was
  // read)
  return connector.ReadPropertyValue(DV_CONVERTER::PROPERTY);
}

DV_CONVERTER::Offer CDVBridgeState::ConverterOffer(CDRMConnector& connector)
{
  return DV_CONVERTER::Decide(DV_CONVERTER::UseOf(g_converterUse), connector.GetType() == "DP",
                              ConverterVerdict(connector));
}

CDVBridgeState::Backend CDVBridgeState::GetBackend(CDRMConnector& connector)
{
  if (connector.SupportsProperty("DVBRIDGE_DV_STANDARD_LAB"))
  {
    // Hades: a DisplayPort connector that carries the tunnel through the converter of its board
    // (DVBRIDGE_DV_CONVERTER): only where the policy offers it (a board where it was seen working,
    // or the user asked for it). A kernel without that property: as before.
    const auto offer = ConverterOffer(connector);
    return !offer.applies || offer.offered ? Backend::KERNEL : Backend::NONE;
  }
  // Hades: an HDMI connector, or a dual-mode DisplayPort one that the card drives as HDMI now
  // (NvidiaDualMode.h): its value is read from the kernel, which sets it on detection
  const std::string type = connector.GetType();
  const auto dualMode = type == "DP" && connector.SupportsProperty(NVIDIA_DUAL_MODE::PROPERTY)
                            ? connector.ReadPropertyValue(NVIDIA_DUAL_MODE::PROPERTY)
                            : std::nullopt;
  if (NVIDIA_DUAL_MODE::DrivenAsHdmi(type, dualMode) &&
      connector.SupportsProperty("NV_HDMI_VSIF_METADATA") &&
      connector.SupportsProperty("max bpc") && connector.SupportsProperty("dithering mode"))
    return Backend::NVIDIA;
  return Backend::NONE;
}

bool CDVBridgeState::SupportsLowLatency(CDRMConnector& connector)
{
  switch (GetBackend(connector))
  {
    case Backend::KERNEL:
      return connector.SupportsProperty("DVBRIDGE_DV_LOW_LATENCY_LAB");
    case Backend::NVIDIA:
      return connector.SupportsProperty("NV_HDMI_DV_LOW_LATENCY");
    default:
      return false;
  }
}

bool CDVBridgeState::SupportsHdr10Tunnel(CDRMConnector& connector)
{
  return GetBackend(connector) == Backend::KERNEL &&
         connector.SupportsProperty("DVBRIDGE_HDR10_TUNNEL_LAB");
}

bool CDVBridgeState::SupportsHdmi14b(CDRMConnector& connector)
{
  switch (GetBackend(connector))
  {
    case Backend::KERNEL:
      return connector.SupportsProperty("DVBRIDGE_DV_HDMI14B_LAB");
    case Backend::NVIDIA:
      return connector.SupportsProperty("NV_HDMI_DV_HDMI14B");
    default:
      return false;
  }
}

unsigned int CDVBridgeState::Hdmi14bVic(const drmModeModeInfo& mode)
{
  const bool interlacedOr3D =
      (mode.flags & (DRM_MODE_FLAG_INTERLACE | DRM_MODE_FLAG_DBLSCAN | DRM_MODE_FLAG_3D_MASK)) != 0;
  return DV_HDMI14B::HdmiVic(mode.hdisplay, mode.vdisplay, mode.clock, mode.htotal, mode.vtotal,
                             interlacedOr3D);
}

void CDVBridgeState::ClearLeftover(CDRMAtomic& drm)
{
  auto* connector = drm.GetConnector();
  if (!connector)
    return;
  // Hades: an HDR10+ InfoFrame of a previous session, whatever else is left (CHDR10PlusOutput)
  if (CHDR10PlusOutput::ClearLeftover(drm, *connector))
    CLog::Log(LOGWARNING, "HDR10+: {} of a previous session is still set on the connector; "
                          "cleared with the first modeset",
              CHDR10PlusOutput::PROPERTY);
  // Only when a transport signal proves it: otherwise nothing here is touched.
  // (Hades: and the Low-Latency or the HDMI 1.4b signalling of either, which go with them)
  const bool kernel = connector->GetPropertyValue("DVBRIDGE_DV_STANDARD_LAB").value_or(0) != 0 ||
                      connector->GetPropertyValue("DVBRIDGE_DV_LOW_LATENCY_LAB").value_or(0) != 0 ||
                      connector->GetPropertyValue("DVBRIDGE_DV_HDMI14B_LAB").value_or(0) != 0 ||
                      connector->GetPropertyValue("DVBRIDGE_HDR10_TUNNEL_LAB").value_or(0) != 0;
  const bool nvidia = connector->GetPropertyValue("NV_HDMI_VSIF_METADATA").value_or(0) != 0 ||
                      connector->GetPropertyValue("NV_HDMI_DV_LOW_LATENCY").value_or(0) != 0 ||
                      connector->GetPropertyValue("NV_HDMI_DV_HDMI14B").value_or(0) != 0;
  if (!kernel && !nvidia)
    return;
  // (On nvidia-drm it may also be the vendor InfoFrame of Kodi's 3D output, which uses the same
  // property: a Kodi that ended while a 3D display was told of a layout, or that one had ended.)
  CLog::Log(LOGWARNING,
            "DVBridge: {} of a previous session is still set on the connector; resetting it "
            "with the first modeset",
            kernel ? "native Dolby Vision output"
                   : "an HDMI vendor InfoFrame (native Dolby Vision output, or 3D output)");
  if (kernel)
    drm.AddProperty(connector, "DVBRIDGE_DV_STANDARD_LAB", 0);
  if (kernel && connector->SupportsProperty("DVBRIDGE_DV_LOW_LATENCY_LAB"))
    drm.AddProperty(connector, "DVBRIDGE_DV_LOW_LATENCY_LAB", 0);
  if (kernel && connector->SupportsProperty("DVBRIDGE_DV_HDMI14B_LAB"))
    drm.AddProperty(connector, "DVBRIDGE_DV_HDMI14B_LAB", 0);
  // (Hades: ... and HDR over the tunnel, whose own HDR metadata is Kodi's, not left by the
  // transport)
  if (kernel && connector->SupportsProperty("DVBRIDGE_HDR10_TUNNEL_LAB"))
    drm.AddProperty(connector, "DVBRIDGE_HDR10_TUNNEL_LAB", 0);
  if (nvidia)
    drm.AddProperty(connector, "NV_HDMI_VSIF_METADATA", 0);
  // (both in the one commit: nvidia-drm takes neither without the other)
  if (nvidia && connector->SupportsProperty("NV_HDMI_DV_LOW_LATENCY"))
    drm.AddProperty(connector, "NV_HDMI_DV_LOW_LATENCY", 0);
  if (nvidia && connector->SupportsProperty("NV_HDMI_DV_HDMI14B"))
    drm.AddProperty(connector, "NV_HDMI_DV_HDMI14B", 0);
  // The transport limited the link to 8 bpc without dither; the ordinary output sets neither.
  if (auto limits = connector->GetRangePropertyLimits("max bpc"))
    drm.AddProperty(connector, "max bpc", limits->second);
  if (auto dither = connector->GetPropertyEnumValue("dithering mode", "auto"))
    drm.AddProperty(connector, "dithering mode", *dither);
  // It also forced full-range RGB and opaque, unblended planes; the ordinary output never sets
  // these either, so they go back to the drivers' defaults. (Hades: but for Kodi's limited range
  // where the driver makes it, CRgbRange: the next mode set asks for "Limited 16:235" again,
  // CWinSystemGbm::StageRgbRange().)
  if (auto range = connector->GetPropertyEnumValue("Broadcast RGB", "Automatic"))
    drm.AddProperty(connector, "Broadcast RGB", *range);
  for (auto* plane : {drm.GetGuiPlane(), drm.GetVideoPlane()})
  {
    if (!plane)
      continue;
    if (auto blend = plane->GetPropertyEnumValue("pixel blend mode", "Pre-multiplied"))
      drm.AddProperty(plane, "pixel blend mode", *blend);
    if (auto alpha = plane->GetRangePropertyLimits("alpha"))
      drm.AddProperty(plane, "alpha", alpha->second);
  }
}

bool CDVBridgeState::Capture(
    CDRMAtomic& drm, uint64_t ownVsif, bool lowLatency, bool hdmi14b, bool hdr10Tunnel)
{
  // Hades: what stands in the way is said (CaptureFailure()); nothing else changes with it
  m_captureFailure.clear();
  const auto fail = [this](std::string why)
  {
    m_captureFailure = std::move(why);
    return false;
  };
  if (Captured())
    return fail("an output is captured already");
  auto* connector = drm.GetConnector();
  auto* crtc = drm.GetCrtc();
  auto* plane = drm.GetGuiPlane() ? drm.GetGuiPlane() : drm.GetVideoPlane();
  if (!connector || !crtc || !plane)
    return fail("no connector, CRTC or plane is in use");
  if (drm.GetGuiPlane() && drm.GetVideoPlane())
    return fail("a GUI plane and a video plane are both in use");
  const Backend backend = GetBackend(*connector);
  if (backend == Backend::NONE)
    return fail("the connector has no Dolby Vision backend");
  // Hades: Low-Latency only where the backend has it (fail closed: no other signal instead)
  if (lowLatency && !SupportsLowLatency(*connector))
    return fail("the driver of the connector cannot send Dolby Vision Low-Latency");
  // Hades: ... and the HDMI 1.4b signalling likewise, never with Low-Latency (the drivers refuse
  // the two together)
  if (hdmi14b && lowLatency)
    return fail("Low-Latency and the HDMI 1.4b signalling are asked for together");
  // Hades: HDR over the tunnel is none of the Dolby Vision signals, and only the kernel's backends
  // have it
  if (hdr10Tunnel && (lowLatency || hdmi14b))
    return fail("HDR over the tunnel is asked for together with a Dolby Vision signal");
  if (hdr10Tunnel && !SupportsHdr10Tunnel(*connector))
    return fail("the driver of the connector cannot send HDR over the tunnel (no "
                "DVBRIDGE_HDR10_TUNNEL_LAB)");
  if (hdmi14b && !SupportsHdmi14b(*connector))
    return fail("the driver of the connector cannot send the older Dolby Vision signalling, the "
                "HDMI 1.4b vendor InfoFrame");
  if (backend == Backend::KERNEL && connector->GetPropertyValue("DVBRIDGE_DV_STANDARD_LAB") != 0)
    return fail("DVBRIDGE_DV_STANDARD_LAB is set on the connector already");
  // Nothing else may already be sending its own HDMI vendor InfoFrame through the property.
  // (But the one that Kodi's 3D output leaves there to tell the display that a 3D layout
  // ended: it says nothing of the picture, and the Dolby one takes its place for good.)
  const auto vsifBefore = connector->GetPropertyValue("NV_HDMI_VSIF_METADATA");
  const bool vsifOwn = ownVsif != 0 && vsifBefore == ownVsif;
  if (backend == Backend::NVIDIA && vsifBefore != 0 && !vsifOwn)
    return fail("another HDMI vendor InfoFrame is set on the connector (NV_HDMI_VSIF_METADATA)");

  std::vector<Property> saved;
  // Hades: the HDMI 1.4b vendor InfoFrame for nvidia-drm, of the mode selected (UseHdmi14bVsif())
  std::array<CDRMPropertyBlob, DV_HDMI14B::HDMI_VICS> hdmi14bVsif;
  unsigned int hdmi14bVic = 0;
  const auto save = [&](CDRMObject* object, const char* name, uint64_t transport,
                        bool required, bool blob, const char* enumName = nullptr) {
    const auto lacks = [&](const std::string& what)
    {
      m_captureFailure = "the " + object->GetTypeName() + " property \"" + name + "\" " + what;
      return false;
    };
    auto value = object->GetPropertyValue(name);
    if (!value)
      return !required || lacks("is not there");
    if (enumName)
    {
      auto selected = object->GetPropertyEnumValue(name, enumName);
      if (!selected)
        return lacks(std::string("has no value \"") + enumName + "\"");
      transport = *selected;
    }
    Property property{object, name, *value, transport, {}, {}};
    if (blob && *value)
    {
      auto* original = drmModeGetPropertyBlob(drm.GetFileDescriptor(), *value);
      if (!original)
        return lacks("could not be read (its blob)");
      property.blob = CDRMPropertyBlob(drm.GetFileDescriptor(), original->data, original->length);
      drmModeFreePropertyBlob(original);
      if (!property.blob.IsValid())
        return lacks("could not be copied (its blob)");
      property.original = property.blob.Get();
    }
    saved.push_back(std::move(property));
    return true;
  };

  if (backend == Backend::KERNEL)
  {
    // Hades: HDR_OUTPUT_METADATA, which native output sets to 0, may not be there. i915 offers
    // the tunnel from display version 9 on (Skylake to Comet Lake, UHD 6xx: intel_dv_lab_policy.h)
    // and attaches HDR_OUTPUT_METADATA to an HDMI connector from display version 10 on
    // (intel_hdmi_add_properties()): such a connector has no HDR metadata to keep or put back.
    // The kernel refuses the tunnel with HDR metadata in the connector state (intel_dv_lab_validate(),
    // amdgpu_dm_dvbridge_check_connector()), and without the property there can be none. Every
    // other property of the transport is still required.
    if (!save(connector, "DVBRIDGE_DV_STANDARD_LAB", 1, true, false) ||
        // Hades: the tunnel carries Low-Latency (linux-9975 to 9977)
        (lowLatency && !save(connector, "DVBRIDGE_DV_LOW_LATENCY_LAB", 1, true, false)) ||
        // Hades: ... or is signalled with the HDMI 1.4b vendor InfoFrame, which the kernel makes
        // for the mode of each commit
        (hdmi14b && !save(connector, "DVBRIDGE_DV_HDMI14B_LAB", 1, true, false)) ||
        // Hades: ... or carries HDR: the kernel then requires the HDR metadata that Kodi sets for
        // the
        // stream (HDR_OUTPUT_METADATA, which is not captured: the transport's 0 would be refused),
        // and
        // sends no Dolby VSIF
        (hdr10Tunnel && !save(connector, "DVBRIDGE_HDR10_TUNNEL_LAB", 1, true, false)) ||
        (!hdr10Tunnel && !save(connector, "HDR_OUTPUT_METADATA", 0, false, true)) ||
        !save(connector, "max bpc", 8, true, false) ||
        !save(connector, "Broadcast RGB", 0, true, false, "Full") ||
        !save(connector, "Colorspace", 0, true, false, "Default") ||
        // Hades: the tunnel is RGB (amdgpu refuses it with another colour format than AUTO or RGB):
        // AUTO with it, and what the user chose, or another program left, put back with its end
        !save(connector, OUTPUT_FORMAT::PROPERTY, 0, false, false, "AUTO"))
      return false;
    if (!connector->SupportsProperty("HDR_OUTPUT_METADATA"))
      CLog::Log(LOGINFO,
                "DVBridge: the connector has no HDR_OUTPUT_METADATA (an HDMI output that sends no HDR "
                "metadata, as on Intel graphics before display version 10): native output keeps and "
                "puts back the rest of the output state");
  }
  else
  {
    // Hades: with the HDMI 1.4b signalling, the HDMI vendor InfoFrame that names the HDMI_VIC of
    // the mode selected (NVKMS refuses one that is not that of the mode of its commit): made here,
    // kept apart, and made again for the mode of a commit that changes it (Stage())
    CDRMPropertyBlob vsif;
    if (hdmi14b)
    {
      const auto* mode = drm.GetSelectedMode();
      hdmi14bVic = mode ? Hdmi14bVic(*mode) : 0;
      const auto payload = DV_HDMI14B::Payload(hdmi14bVic);
      hdmi14bVsif[hdmi14bVic] =
          CDRMPropertyBlob(drm.GetFileDescriptor(), payload.data(), payload.size());
      if (!hdmi14bVsif[hdmi14bVic].IsValid())
        return fail("the blob of the HDMI 1.4b vendor InfoFrame could not be made");
    }
    else
    {
      const uint8_t* payload = lowLatency ? DOLBY_VSIF_PAYLOAD_LOW_LATENCY : DOLBY_VSIF_PAYLOAD;
      vsif = CDRMPropertyBlob(drm.GetFileDescriptor(), payload, sizeof(DOLBY_VSIF_PAYLOAD));
      if (!vsif.IsValid())
        return fail("the blob of the Dolby vendor InfoFrame could not be made");
    }
    if (!save(connector, "NV_HDMI_VSIF_METADATA",
              hdmi14b ? hdmi14bVsif[hdmi14bVic].Get() : vsif.Get(), true, true))
      return false;
    saved.back().transportBlob = std::move(vsif);
    if (vsifOwn)
    {
      // (not put back when native output ends: the property is left empty)
      saved.back().blob = CDRMPropertyBlob();
      saved.back().original = 0;
    }

    // "Broadcast RGB" is not touched on nvidia-drm: RGB output is full range by default, and the
    // AVI InfoFrame says so when the sink can select the RGB range (checked from the EDID). (Hades:
    // with Hades' drivers the property exists, and with the Dolby VSIF in the state the kernel keeps
    // the head in full range whatever it says, nvidia-open-kernel-modules-9056)
    // (Hades: with Low-Latency, NVKMS says YCbCr 4:2:2 there instead, nvidia-open-kernel-modules-9030)
    // (Hades: with the HDMI 1.4b signalling, NVKMS sends AVI VIC 0 in the modes of an HDMI_VIC,
    // nvidia-open-kernel-modules-9045; nvidia-drm takes that InfoFrame only with the property, 8
    // bpc, the default colorimetry and no HDR metadata)
    if ((lowLatency && !save(connector, "NV_HDMI_DV_LOW_LATENCY", 1, true, false)) ||
        (hdmi14b && !save(connector, "NV_HDMI_DV_HDMI14B", 1, true, false)) ||
        // Hades: HDMI VRR left off while the transport is on, where nvidia-drm has the property
        // (Turing and Ampere: CHdmiVrrOff); not required, and put back with the end of the
        // transport
        !save(connector, CHdmiVrrOff::PROPERTY, 1, false, false) ||
        !save(connector, "HDR_OUTPUT_METADATA", 0, true, true) ||
        !save(connector, "max bpc", 8, true, false) ||
        !save(connector, "dithering mode", 0, true, false, "off") ||
        // Hades: the tunnel is RGB: NVIDIA's colour format (driver 620) is "auto" with it, and what
        // the
        // user chose, or another program left, is put back with its end
        !save(connector, OUTPUT_FORMAT::PROPERTY_NVIDIA, 0, false, false, "auto") ||
        !save(connector, "Colorspace", 0, true, false, "Default") ||
        !save(crtc, "NV_CRTC_REGAMMA_TF", 0, false, false, "Default") ||
        !save(crtc, "NV_CRTC_REGAMMA_LUT", 0, false, true) ||
        !save(crtc, "NV_CRTC_REGAMMA_DIVISOR", NV_S31_32_ONE, false, false) ||
        !save(crtc, "NV_CRTC_COLOR_PASSTHROUGH", 0, false, false) ||
        !save(plane, "NV_INPUT_COLORSPACE", 0, false, false, "None") ||
        !save(plane, "NV_HDR_STATIC_METADATA", 0, false, true) ||
        !save(plane, "NV_PLANE_LMS_CTM", 0, false, true) ||
        !save(plane, "NV_PLANE_LMS_TO_ITP_CTM", 0, false, true) ||
        !save(plane, "NV_PLANE_ITP_TO_LMS_CTM", 0, false, true) ||
        !save(plane, "NV_PLANE_BLEND_CTM", 0, false, true) ||
        !save(plane, "NV_PLANE_DEGAMMA_TF", 0, false, false, "Default") ||
        !save(plane, "NV_PLANE_DEGAMMA_LUT", 0, false, true) ||
        !save(plane, "NV_PLANE_DEGAMMA_MULTIPLIER", NV_S31_32_ONE, false, false) ||
        !save(plane, "NV_PLANE_TMO_LUT", 0, false, true) ||
        !save(plane, "NV_PLANE_COLOR_PASSTHROUGH", 0, false, false))
      return false;
  }

  if (!save(crtc, "CTM", 0, false, true) ||
      !save(crtc, "GAMMA_LUT", 0, false, true) ||
      !save(crtc, "DEGAMMA_LUT", 0, false, true) ||
      !save(crtc, "VRR_ENABLED", 0, false, false) ||
      !save(plane, "rotation", DRM_MODE_ROTATE_0, false, false) ||
      !save(plane, "alpha", 65535, false, false) ||
      !save(plane, "COLOR_PIPELINE", 0, false, false) ||
      !save(plane, "pixel blend mode", 0, false, false, "None"))
    return false;

  // Do not silently corrupt tunnel bytes with another plane or hardware cursor.
  auto* planes = drmModeGetPlaneResources(drm.GetFileDescriptor());
  if (!planes)
    return fail("the planes could not be listed");
  std::string clash;
  for (uint32_t i = 0; i < planes->count_planes; ++i)
  {
    auto* other = drmModeGetPlane(drm.GetFileDescriptor(), planes->planes[i]);
    if (!other)
    {
      if (clash.empty())
        clash = "a plane could not be read";
      break;
    }
    if (other->plane_id != plane->GetId() && other->crtc_id == crtc->GetCrtcId() && clash.empty())
      clash = "another plane (" + std::to_string(other->plane_id) +
              ") is on the CRTC: what it shows would mix with the transport";
    drmModeFreePlane(other);
  }
  drmModeFreePlaneResources(planes);
  if (!clash.empty())
    return fail(clash);
  m_saved = std::move(saved);
  m_owner = &drm;
  m_backend = backend;
  m_lowLatency = lowLatency;
  m_hdr10Tunnel = hdr10Tunnel;
  m_hdmi14b = hdmi14b;
  m_hdmi14bVsif = std::move(hdmi14bVsif);
  m_hdmi14bVic = hdmi14b && backend == Backend::NVIDIA ? static_cast<int>(hdmi14bVic) : -1;
  // Hades: a dual-mode DisplayPort connector that nvidia-drm drives as HDMI brings its link up from
  // scratch for native output (NVIDIA_DUAL_MODE::LinkFromScratch()); an HDMI one does not
  {
    const std::string type = connector->GetType();
    const auto dualMode = type == "DP" && connector->SupportsProperty(NVIDIA_DUAL_MODE::PROPERTY)
                              ? connector->ReadPropertyValue(NVIDIA_DUAL_MODE::PROPERTY)
                              : std::nullopt;
    m_linkFromScratch =
        backend == Backend::NVIDIA && NVIDIA_DUAL_MODE::LinkFromScratch(type, dualMode);
  }
  m_entryRestart = true;
  m_entryNotice = true;
  // Hades: what the driver said of an earlier native output is not about this one
  drm.ClearDVRefused();
  for (const auto& property : m_saved)
  {
    CLog::Log(LOGDEBUG, "DVBridge: capture object={} property={} original={} transport={}",
              property.object->GetId(), property.name, property.original, property.transport);
    if (property.name == CHdmiVrrOff::PROPERTY)
      CLog::Log(LOGINFO,
                "DVBridge: HDMI VRR is left off while Dolby Vision is on ({} 1, it had {}): the "
                "display gets no EMP of HDMI VRR beside the Dolby InfoFrame; the end of native "
                "output puts it back",
                CHdmiVrrOff::PROPERTY, property.original);
  }
  CLog::Log(LOGDEBUG,
            "DVBridge: output state captured connector={} crtc={} plane={} properties={} "
            "low_latency={} hdmi14b={} hdr10_tunnel={}",
            connector->GetId(), crtc->GetId(), plane->GetId(), m_saved.size(), lowLatency, hdmi14b,
            hdr10Tunnel);
  return true;
}

bool CDVBridgeState::UseHdmi14bVsif(CDRMAtomic& drm)
{
  const auto* mode = drm.GetSelectedMode();
  const unsigned int vic = mode ? Hdmi14bVic(*mode) : 0;
  if (static_cast<int>(vic) == m_hdmi14bVic)
    return true;
  auto& blob = m_hdmi14bVsif[vic];
  if (!blob.IsValid())
  {
    const auto payload = DV_HDMI14B::Payload(vic);
    blob = CDRMPropertyBlob(drm.GetFileDescriptor(), payload.data(), payload.size());
    if (!blob.IsValid())
    {
      CLog::Log(LOGERROR, "DVBridge: the blob of the HDMI 1.4b vendor InfoFrame of HDMI_VIC {} "
                          "could not be made",
                vic);
      return false;
    }
  }
  for (auto& property : m_saved)
  {
    if (property.name == "NV_HDMI_VSIF_METADATA")
    {
      property.transport = blob.Get();
      CLog::Log(LOGDEBUG,
                "DVBridge: the HDMI 1.4b vendor InfoFrame names HDMI_VIC {} (was {}), for the "
                "mode {}x{} ({} kHz)",
                vic, m_hdmi14bVic, mode ? mode->hdisplay : 0, mode ? mode->vdisplay : 0,
                mode ? mode->clock : 0);
      m_hdmi14bVic = static_cast<int>(vic);
      return true;
    }
  }
  return false;
}

bool CDVBridgeState::Stage(CDRMAtomic& drm, bool restore)
{
  if (!Captured() || m_owner != &drm || m_saved.front().object != drm.GetConnector())
    return false;
  // Hades: the HDMI 1.4b vendor InfoFrame of nvidia-drm names the HDMI_VIC of the mode that this
  // commit sets: it changes in the same commit as the mode (restored, it goes with the rest)
  if (!restore && m_hdmi14b && m_backend == Backend::NVIDIA && !UseHdmi14bVsif(drm))
    return false;
  bool valid = true;
  for (const auto& property : m_saved)
    valid &= drm.AddProperty(property.object, property.name.c_str(),
                             restore ? property.original : property.transport);
  return valid;
}
