/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "DVBridgeState.h"
#include "DRMAtomic.h"
#include "DRMConnector.h"

#include <cstdint>

using namespace KODI::WINDOWING::GBM;

namespace
{
// Dolby VSIF payload: IEEE OUI 00-D0-46 followed by 24 content bytes with only the Dolby
// Vision signal bit set (no low latency, backlight, auxiliary or L11 data). These are the
// bytes the Intel backend's kernel packs (hdmi_dolby_vendor_infoframe_pack); nvidia-drm adds
// the InfoFrame header (type 0x81, version 1, length 27) and the checksum.
constexpr uint8_t DOLBY_VSIF_PAYLOAD[27] = {0x46, 0xD0, 0x00, 0x02};

// 1.0 in the S31.32 fixed point of NV_PLANE_DEGAMMA_MULTIPLIER and NV_CRTC_REGAMMA_DIVISOR.
constexpr uint64_t NV_S31_32_ONE = uint64_t{1} << 32;
} // namespace

CDVBridgeState::Backend CDVBridgeState::GetBackend(CDRMConnector& connector)
{
  if (connector.SupportsProperty("DVBRIDGE_DV_STANDARD_LAB"))
    return Backend::KERNEL;
  if (connector.GetType() == "HDMI-A" && connector.SupportsProperty("NV_HDMI_VSIF_METADATA") &&
      connector.SupportsProperty("max bpc") && connector.SupportsProperty("dithering mode"))
    return Backend::NVIDIA;
  return Backend::NONE;
}

void CDVBridgeState::ClearLeftover(CDRMAtomic& drm)
{
  auto* connector = drm.GetConnector();
  if (!connector)
    return;
  // Only when a transport signal proves it: otherwise nothing here is touched.
  const bool kernel = connector->GetPropertyValue("DVBRIDGE_DV_STANDARD_LAB").value_or(0) != 0;
  const bool nvidia = connector->GetPropertyValue("NV_HDMI_VSIF_METADATA").value_or(0) != 0;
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
  if (nvidia)
    drm.AddProperty(connector, "NV_HDMI_VSIF_METADATA", 0);
  // The transport limited the link to 8 bpc without dither; the ordinary output sets neither.
  if (auto limits = connector->GetRangePropertyLimits("max bpc"))
    drm.AddProperty(connector, "max bpc", limits->second);
  if (auto dither = connector->GetPropertyEnumValue("dithering mode", "auto"))
    drm.AddProperty(connector, "dithering mode", *dither);
  // It also forced full-range RGB and opaque, unblended planes; the ordinary output never sets
  // these either, so they go back to the drivers' defaults.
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

bool CDVBridgeState::Capture(CDRMAtomic& drm, uint64_t ownVsif)
{
  if (Captured())
    return false;
  auto* connector = drm.GetConnector();
  auto* crtc = drm.GetCrtc();
  auto* plane = drm.GetGuiPlane() ? drm.GetGuiPlane() : drm.GetVideoPlane();
  if (!connector || !crtc || !plane || (drm.GetGuiPlane() && drm.GetVideoPlane()))
    return false;
  const Backend backend = GetBackend(*connector);
  if (backend == Backend::NONE)
    return false;
  if (backend == Backend::KERNEL && connector->GetPropertyValue("DVBRIDGE_DV_STANDARD_LAB") != 0)
    return false;
  // Nothing else may already be sending its own HDMI vendor InfoFrame through the property.
  // (But the one that Kodi's 3D output leaves there to tell the display that a 3D layout
  // ended: it says nothing of the picture, and the Dolby one takes its place for good.)
  const auto vsifBefore = connector->GetPropertyValue("NV_HDMI_VSIF_METADATA");
  const bool vsifOwn = ownVsif != 0 && vsifBefore == ownVsif;
  if (backend == Backend::NVIDIA && vsifBefore != 0 && !vsifOwn)
    return false;

  std::vector<Property> saved;
  const auto save = [&](CDRMObject* object, const char* name, uint64_t transport,
                        bool required, bool blob, const char* enumName = nullptr) {
    auto value = object->GetPropertyValue(name);
    if (!value)
      return !required;
    if (enumName)
    {
      auto selected = object->GetPropertyEnumValue(name, enumName);
      if (!selected)
        return false;
      transport = *selected;
    }
    Property property{object, name, *value, transport, {}, {}};
    if (blob && *value)
    {
      auto* original = drmModeGetPropertyBlob(drm.GetFileDescriptor(), *value);
      if (!original)
        return false;
      property.blob = CDRMPropertyBlob(drm.GetFileDescriptor(), original->data, original->length);
      drmModeFreePropertyBlob(original);
      if (!property.blob.IsValid())
        return false;
      property.original = property.blob.Get();
    }
    saved.push_back(std::move(property));
    return true;
  };

  if (backend == Backend::KERNEL)
  {
    if (!save(connector, "DVBRIDGE_DV_STANDARD_LAB", 1, true, false) ||
        !save(connector, "HDR_OUTPUT_METADATA", 0, true, true) ||
        !save(connector, "max bpc", 8, true, false) ||
        !save(connector, "Broadcast RGB", 0, true, false, "Full") ||
        !save(connector, "Colorspace", 0, true, false, "Default"))
      return false;
  }
  else
  {
    CDRMPropertyBlob vsif(drm.GetFileDescriptor(), DOLBY_VSIF_PAYLOAD, sizeof(DOLBY_VSIF_PAYLOAD));
    if (!vsif.IsValid() || !save(connector, "NV_HDMI_VSIF_METADATA", vsif.Get(), true, true))
      return false;
    saved.back().transportBlob = std::move(vsif);
    if (vsifOwn)
    {
      // (not put back when native output ends: the property is left empty)
      saved.back().blob = CDRMPropertyBlob();
      saved.back().original = 0;
    }

    // No "Broadcast RGB" on nvidia-drm: RGB output is full range by default, and the AVI
    // InfoFrame says so when the sink can select the RGB range (checked from the EDID).
    if (!save(connector, "HDR_OUTPUT_METADATA", 0, true, true) ||
        !save(connector, "max bpc", 8, true, false) ||
        !save(connector, "dithering mode", 0, true, false, "off") ||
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
    return false;
  bool safe = true;
  for (uint32_t i = 0; i < planes->count_planes; ++i)
  {
    auto* other = drmModeGetPlane(drm.GetFileDescriptor(), planes->planes[i]);
    if (!other)
    {
      safe = false;
      break;
    }
    safe &= other->plane_id == plane->GetId() || other->crtc_id != crtc->GetCrtcId();
    drmModeFreePlane(other);
  }
  drmModeFreePlaneResources(planes);
  if (!safe)
    return false;
  m_saved = std::move(saved);
  m_owner = &drm;
  m_backend = backend;
  // Hades: what the driver said of an earlier native output is not about this one
  drm.ClearDVRefused();
  for (const auto& property : m_saved)
    CLog::Log(LOGDEBUG, "DVBridge: capture object={} property={} original={} transport={}",
              property.object->GetId(), property.name, property.original, property.transport);
  CLog::Log(LOGDEBUG, "DVBridge: output state captured connector={} crtc={} plane={} properties={}",
            connector->GetId(), crtc->GetId(), plane->GetId(), m_saved.size());
  return true;
}

bool CDVBridgeState::Stage(CDRMAtomic& drm, bool restore)
{
  if (!Captured() || m_owner != &drm || m_saved.front().object != drm.GetConnector())
    return false;
  bool valid = true;
  for (const auto& property : m_saved)
    valid &= drm.AddProperty(property.object, property.name.c_str(),
                             restore ? property.original : property.transport);
  return valid;
}
