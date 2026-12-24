/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DRMUtils.h"

#include "DRMKeepOutputs.h"
#include "FbModifiers.h"
#include "ServiceBroker.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIUtils.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/DRMHelpers.h"
#include "utils/DisplayInfo.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/Mode48.h"
#include "windowing/gbm/ModeListRefresh.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <stdexcept>

#include "PlatformDefs.h"

using namespace KODI::WINDOWING::GBM;

namespace
{

// Hades: the outputs that the user keeps on, read once, the first time they are asked for
const KEEP_OUTPUTS::CKeepOutputs& KeptOutputs()
{
  static const KEEP_OUTPUTS::CKeepOutputs kept = []
  {
    KEEP_OUTPUTS::CKeepOutputs list;
    const std::string path =
        CSpecialProtocol::TranslatePath("special://masterprofile/hades-keep-outputs");
    std::ifstream in(path);
    if (in)
    {
      list.Parse(in);
      if (list.Any())
        CLog::Log(LOGINFO, "GBM: outputs kept on for their sound ({}): {}", path,
                  list.Describe());
    }
    return list;
  }();
  return kept;
}

// Hades: the CRTC that the atomic state of a connector names (its property CRTC_ID), on a handle
// that asked for atomic modesetting; none where the driver does not have that property
std::optional<uint64_t> AtomicCrtcOf(int fd, uint32_t connectorId)
{
  drmModeObjectPropertiesPtr properties =
      drmModeObjectGetProperties(fd, connectorId, DRM_MODE_OBJECT_CONNECTOR);
  if (!properties)
    return std::nullopt;
  std::optional<uint64_t> crtc;
  for (uint32_t i = 0; i < properties->count_props && !crtc; i++)
  {
    drmModePropertyPtr property = drmModeGetProperty(fd, properties->props[i]);
    if (property && strcmp(property->name, "CRTC_ID") == 0)
      crtc = properties->prop_values[i];
    drmModeFreeProperty(property);
  }
  drmModeFreeObjectProperties(properties);
  return crtc;
}

// DRMStereo.h has the values of drm_mode.h without including it
static_assert(STEREO::FLAG_INTERLACE == DRM_MODE_FLAG_INTERLACE);
static_assert(STEREO::FLAG_DBLSCAN == DRM_MODE_FLAG_DBLSCAN);
static_assert(STEREO::FLAG_3D_MASK == DRM_MODE_FLAG_3D_MASK);
static_assert(STEREO::FLAG_3D_FRAME_PACKING == DRM_MODE_FLAG_3D_FRAME_PACKING);
static_assert(STEREO::FLAG_3D_TOP_AND_BOTTOM == DRM_MODE_FLAG_3D_TOP_AND_BOTTOM);
static_assert(STEREO::FLAG_3D_SIDE_BY_SIDE_HALF == DRM_MODE_FLAG_3D_SIDE_BY_SIDE_HALF);

STEREO::Mode StereoModeOf(const drmModeModeInfo& mode)
{
  STEREO::Mode timing;
  timing.clock = mode.clock;
  timing.hdisplay = mode.hdisplay;
  timing.hsyncStart = mode.hsync_start;
  timing.hsyncEnd = mode.hsync_end;
  timing.htotal = mode.htotal;
  timing.hskew = mode.hskew;
  timing.vdisplay = mode.vdisplay;
  timing.vsyncStart = mode.vsync_start;
  timing.vsyncEnd = mode.vsync_end;
  timing.vtotal = mode.vtotal;
  timing.vscan = mode.vscan;
  timing.flags = mode.flags;
  return timing;
}

void DrmFbDestroyCallback(gbm_bo* bo, void* data)
{
  drm_fb* fb = static_cast<drm_fb*>(data);
  const int drm_fd = gbm_device_get_fd(gbm_bo_get_device(bo));

  // Hades: closed, not removed, where the screen may still show it (ReleaseFramebuffer())
  ReleaseFramebuffer(drm_fd, fb->opaque_fb_id, fb->keepOnScreen);

  if (fb->fb_id > 0)
  {
    CLog::LogF(LOGDEBUG, "{} framebuffer: {}", fb->keepOnScreen ? "Closing" : "Removing",
               fb->fb_id);
    ReleaseFramebuffer(drm_fd, fb->fb_id, fb->keepOnScreen);
  }

  delete fb;
}

// The driver of a device: "i915", "amdgpu", "nvidia-drm"
std::string DriverOf(int fd)
{
  std::string driver;
  if (drmVersionPtr version = drmGetVersion(fd))
  {
    if (version->name)
      driver = version->name;
    drmFreeVersion(version);
  }
  return driver;
}

// An output as the choice among the outputs looks at it (DRMOutputChoice.h). display: its
// display is looked at too (the EDID), which the name of the output does not take. later: for
// a start of Kodi that is still to come, the display of an HDMI output that is connected and
// off is looked at as well (by then it is on: WouldChooseAnother()), and what is read of a
// display is not written to the log again each time.
DRMOutput Describe(CDRMConnector& connector,
                   const std::string& device,
                   bool display,
                   bool later = false)
{
  DRMOutput output;
  output.name = connector.GetName();
  output.type = connector.GetType();
  output.device = device;
  output.connected = connector.IsConnected();
  output.usable = output.connected && connector.GetEncoderId() > 0;
  output.nonDesktop = connector.GetPropertyValue("non-desktop").value_or(0) != 0;
  // Hades: the name of its display, which the settings show it by (read without the rest of
  // the EDID, and without a word in the log)
  if (output.connected)
  {
    const std::vector<uint8_t> edid = connector.GetEDID();
    output.model = EdidDisplayName(edid);
    // (... and what tells the display from another: CDRMDisplayWatch::GoneToPanel())
    output.edid = EdidSum(edid);
  }
  // (only where it can make a difference)
  if (display && (later ? output.connected : output.usable) && output.type == "HDMI-A" &&
      !output.nonDesktop)
  {
    const auto info = KODI::UTILS::CDisplayInfo::Create(connector.GetEDID(), !later);
    output.dolbyVision = info && info->SupportsStandardDolbyVision();
  }
  return output;
}

// One graphics device, as it is found when the outputs of all of them are looked at
struct SurveyedDevice
{
  drmDevicePtr device{nullptr};
  std::string driver;
  std::string place; // its address on the bus, or the name of its node
  std::string name; // what tells it from the others: DeviceNames()
  std::string unfit; // why Kodi cannot show itself with it; empty when it can
  // whether it could be asked this time: one that could not be opened or read says nothing of
  // what is connected to it
  bool read{true};
  std::vector<DRMOutput> outputs;
};

std::string PlaceOf(drmDevicePtr device)
{
  if (device->bustype == DRM_BUS_PCI)
  {
    const drmPciBusInfoPtr pci = device->businfo.pci;
    return fmt::format("{:04x}:{:02x}:{:02x}.{:x}", static_cast<unsigned int>(pci->domain),
                       static_cast<unsigned int>(pci->bus), static_cast<unsigned int>(pci->dev),
                       static_cast<unsigned int>(pci->func));
  }

  const std::string node = device->nodes[DRM_NODE_PRIMARY];
  return node.substr(node.find_last_of('/') + 1);
}

// Looks at one device: it is opened for the question and closed again. What is wrong with a
// device that cannot be asked is not in the way of the others: it has no outputs then.
// Closing a device that nothing else has open makes the kernel put its console back on it,
// which turns on the displays connected to it: Survey() relies on that.
// later: the look is for a start of Kodi that is still to come (see Describe()).
void Look(SurveyedDevice& found, bool atomic, bool later = false)
{
  found.outputs.clear();
  found.unfit.clear();
  found.read = true;

  const char* node = found.device->nodes[DRM_NODE_PRIMARY];
  const int fd = open(node, O_RDWR | O_CLOEXEC);
  if (fd < 0)
  {
    found.unfit = "it cannot be opened";
    found.read = false;
    return;
  }

  found.driver = DriverOf(fd);

  if (drmModeResPtr resources = drmModeGetResources(fd))
  {
    const std::vector<uint32_t> ids(resources->connectors,
                                    resources->connectors + resources->count_connectors);
    drmModeFreeResources(resources);

    try
    {
      for (const uint32_t id : ids)
      {
        CDRMConnector connector(fd, id);
        found.outputs.emplace_back(Describe(connector, "", true, later));
      }
    }
    catch (const std::exception& error)
    {
      CLog::LogF(LOGWARNING, "{}: {}", node, error.what());
      found.outputs.clear();
      found.unfit = "its outputs cannot be read";
      found.read = false;
    }
  }
  else
  {
    found.unfit = "it has no outputs";
    found.read = false;
  }

  // Kodi draws with the device that it shows itself on: a device that only shows what
  // another one draws (a USB display, the framebuffer that the firmware left) is not for it.
  if (found.unfit.empty() && !(found.device->available_nodes & 1 << DRM_NODE_RENDER))
    found.unfit = "it cannot draw";

  if (found.unfit.empty() && atomic && drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1) != 0)
    found.unfit = "it has no atomic modesetting";

  close(fd);
}

// The outputs of each device for the choice: those of a device that Kodi cannot show itself
// with are left out
std::vector<std::vector<DRMOutput>> FitOutputs(const std::vector<SurveyedDevice>& found)
{
  std::vector<std::vector<DRMOutput>> outputs;
  for (const SurveyedDevice& device : found)
    outputs.emplace_back(device.unfit.empty() ? device.outputs : std::vector<DRMOutput>());
  return outputs;
}

// The graphics devices that have outputs to ask for, not yet looked at
std::vector<SurveyedDevice> DevicesToLookAt(const std::vector<drmDevicePtr>& devices)
{
  std::vector<SurveyedDevice> found;
  for (const auto device : devices)
  {
    if (!device || !(device->available_nodes & 1 << DRM_NODE_PRIMARY))
      continue;

    found.emplace_back();
    found.back().device = device;
    found.back().place = PlaceOf(device);
  }
  return found;
}

// What was found, as it is kept and compared with a later look (DRMOutputChoice.h)
DRMLook AsLook(const std::vector<SurveyedDevice>& found)
{
  DRMLook look;
  look.outputs = FitOutputs(found);
  for (const SurveyedDevice& device : found)
  {
    look.nodes.emplace_back(device.device->nodes[DRM_NODE_PRIMARY]);
    look.read.push_back(device.read);
  }
  return look;
}

// Looks at each of them (Look()) and names each so that it is told from the others
void LookAtAll(std::vector<SurveyedDevice>& found, bool atomic, bool later = false)
{
  std::vector<std::string> drivers;
  std::vector<std::string> places;
  for (SurveyedDevice& device : found)
  {
    Look(device, atomic, later);
    drivers.emplace_back(device.driver);
    places.emplace_back(device.place);
  }

  const std::vector<std::string> names = DeviceNames(drivers, places);
  for (std::size_t i = 0; i < found.size(); ++i)
  {
    found[i].name = names[i];
    for (DRMOutput& output : found[i].outputs)
      output.device = names[i];
  }
}

// All the graphics devices and their outputs. Empty with fewer than two devices: there is
// nothing to choose then, and nothing is opened for it.
std::vector<SurveyedDevice> Survey(const std::vector<drmDevicePtr>& devices, bool atomic)
{
  std::vector<SurveyedDevice> found = DevicesToLookAt(devices);

  if (found.size() < 2)
    return {};

  LookAtAll(found, atomic);

  // The console of the kernel drives the displays of one device only: a display on another
  // device is connected and off, and Kodi takes over an output that is on. Having been closed
  // just now, each device has turned on what is connected to it (see Look()), so that a second
  // look finds it on. Without it the first start after a boot would show Kodi on one display
  // and every later one on another.
  if (AnyOutputOff(FitOutputs(found)))
  {
    CLog::LogF(LOGINFO, "a display is connected and off: the graphics devices are looked at again");
    LookAtAll(found, atomic);
  }

  return found;
}

// Told without debug logging too: with two devices, which display Kodi came up on, and why not
// on the other, is the first thing that is asked.
void Tell(const std::vector<SurveyedDevice>& found, int best)
{
  for (std::size_t i = 0; i < found.size(); ++i)
  {
    std::string displays;
    for (const DRMOutput& output : found[i].outputs)
    {
      if (!output.connected)
        continue;
      if (!displays.empty())
        displays += ", ";
      displays += output.name;
      displays += !output.usable ? " (connected, off)"
                                 : output.dolbyVision ? " (on, Dolby Vision)" : " (on)";
    }

    CLog::LogF(LOGINFO, "{} ({}): {}{}{}", found[i].device->nodes[DRM_NODE_PRIMARY],
               found[i].name, displays.empty() ? std::string("no display") : displays,
               found[i].unfit.empty() ? std::string() : "; not for Kodi: " + found[i].unfit,
               static_cast<int>(i) == best ? "; this is the device that is used" : "");
  }
}
} // namespace

CDRMUtils::~CDRMUtils()
{
  DestroyDrm();
}

namespace
{
// Hades: "Try 48 Hz on this display" (windowing/Mode48.h): the 48 Hz mode (with ntsc, 47.952 Hz)
// made of a mode of the display: of a 24 Hz mode of CTA-861, the same timing at twice its clock, or
// of a 60 Hz one, the same timing at four fifths of it
bool MakeDoubled(const drmModeModeInfo& base, bool ntsc, drmModeModeInfo& made)
{
  using namespace KODI::WINDOWING;
  MODE48::Timing timing;
  timing.clock = static_cast<int>(base.clock);
  timing.hdisplay = base.hdisplay;
  timing.hsyncStart = base.hsync_start;
  timing.hsyncEnd = base.hsync_end;
  timing.htotal = base.htotal;
  timing.vdisplay = base.vdisplay;
  timing.vsyncStart = base.vsync_start;
  timing.vsyncEnd = base.vsync_end;
  timing.vtotal = base.vtotal;
  timing.flags = base.flags;
  const std::optional<MODE48::Timing> timing48 = MODE48::Made(timing, ntsc);
  if (!timing48)
    return false;
  made = base;
  made.clock = static_cast<uint32_t>(timing48->clock);
  // (rounded, as the kernel gives the 1/1.001 variant of a mode: drm_mode_vrefresh())
  made.vrefresh = 48;
  made.type = DRM_MODE_TYPE_USERDEF;
  return true;
}
} // namespace

bool CDRMUtils::SetMode(const RESOLUTION_INFO& res)
{
  // Hades: CheckConnector() may read the connector again; of what was read before, what can no
  // longer be read goes, but the read that the selected mode is a mode of, before and after this
  // (CDRMConnector::ForgetBefore())
  const drmModeModeInfo* was = m_mode;
  if (!m_connector->CheckConnector())
  {
    m_connector->ForgetBefore({was});
    return false;
  }

  // Hades: a 48 Hz mode made for a video ("Try 48 Hz on this display"), which is in no list: made
  // again of the mode it was made of, which must still be at its place
  if (!res.strDoubledFrom.empty())
  {
    drmModeModeInfo* slot = m_mode == &m_doubled[0] ? &m_doubled[1] : &m_doubled[0];
    if (!DoubledModeOf(res, *slot))
    {
      CLog::LogF(LOGERROR, "the 48 Hz mode {} cannot be made: the mode it was made of is no "
                           "longer at its place ({})",
                 res.strMode, res.strDoubledFrom);
      m_connector->ForgetBefore({was});
      return false;
    }
    m_mode = slot;
    m_doubledOutcome.store(KODI::WINDOWING::MODE48::OUTCOME_PENDING, std::memory_order_release);
  }
  else
    m_mode = m_connector->GetModeForIndex(std::atoi(res.strId.c_str()));
  m_width = res.iWidth;
  m_height = res.iHeight;
  m_connector->ForgetBefore({was, m_mode});

  CLog::LogF(LOGDEBUG, "Found crtc mode: {}x{}{} @ {} Hz", m_mode->hdisplay, m_mode->vdisplay,
             m_mode->flags & DRM_MODE_FLAG_INTERLACE ? "i" : "", m_mode->vrefresh);

  return true;
}

void CDRMUtils::ReselectMode(const drmModeModeInfo* mode)
{
  // (Hades: a 48 Hz mode made for a video is in no read of the connector: SetMode())
  if (mode && (mode == &m_doubled[0] || mode == &m_doubled[1]))
  {
    m_mode = mode == &m_doubled[0] ? &m_doubled[0] : &m_doubled[1];
    return;
  }
  for (int i = 0; m_connector && mode && i < m_connector->GetModesCount(); i++)
  {
    if (m_connector->GetModeForIndex(i) == mode)
    {
      m_mode = m_connector->GetModeForIndex(i);
      return;
    }
  }
}

bool CDRMUtils::DoubledModeOf(const RESOLUTION_INFO& res, drmModeModeInfo& made) const
{
  int place = -1;
  int clock = 0;
  bool ntsc = false;
  const drmModeModeInfo* base = nullptr;
  if (m_connector &&
      KODI::WINDOWING::MODE48::ParseDoubledFrom(res.strDoubledFrom, place, clock, ntsc) &&
      place < m_connector->GetModesCount())
    base = m_connector->GetModeForIndex(place);
  return base && static_cast<int>(base->clock) == clock && base->hdisplay == res.iScreenWidth &&
         base->vdisplay == res.iScreenHeight && MakeDoubled(*base, ntsc, made);
}

bool CDRMUtils::DoubledModeInfo(int place, bool ntsc, RESOLUTION_INFO& info)
{
  const std::vector<drmModeModeInfo> modes = GetConnectorModes();
  if (place < 0 || place >= static_cast<int>(modes.size()))
    return false;
  drmModeModeInfo made;
  if (!MakeDoubled(modes[static_cast<size_t>(place)], ntsc, made))
    return false;
  info = GetResolutionInfo(&made);
  info.strDoubledFrom = KODI::WINDOWING::MODE48::DoubledFrom(
      place, static_cast<int>(modes[static_cast<size_t>(place)].clock), ntsc);
  return true;
}

void CDRMUtils::DoubledModeShown(bool shown)
{
  if (m_mode != &m_doubled[0] && m_mode != &m_doubled[1])
    return;
  int pending = KODI::WINDOWING::MODE48::OUTCOME_PENDING;
  m_doubledOutcome.compare_exchange_strong(
      pending, shown ? KODI::WINDOWING::MODE48::OUTCOME_SHOWN
                     : KODI::WINDOWING::MODE48::OUTCOME_REFUSED,
      std::memory_order_acq_rel);
}

std::vector<drmModeModeInfo> CDRMUtils::GetConnectorModes() const
{
  std::vector<drmModeModeInfo> modes;
  if (!m_connector)
    return modes;

  modes.reserve(m_connector->GetModesCount());
  for (int i = 0; i < m_connector->GetModesCount(); i++)
    modes.push_back(*m_connector->GetModeForIndex(i));
  return modes;
}

void CDRMUtils::TakeConnectorModes(drmModeConnector* probed, int screenPlace)
{
  if (!m_connector)
  {
    drmModeFreeConnector(probed);
    return;
  }

  const drmModeModeInfo* was = m_mode;
  m_connector->Adopt(probed);
  if (screenPlace >= 0 && screenPlace < m_connector->GetModesCount())
    m_mode = m_connector->GetModeForIndex(screenPlace);
  // Hades: ... and of what was read before, what can no longer be read goes, but the read that the
  // selected mode is a mode of (CDRMConnector::ForgetBefore())
  m_connector->ForgetBefore({was, m_mode});
}

drm_fb* CDRMUtils::DrmFbGetFromBo(struct gbm_bo* bo)
{
  {
    struct drm_fb* fb = static_cast<drm_fb*>(gbm_bo_get_user_data(bo));
    if (fb)
      return fb;
  }

  struct drm_fb* fb = new drm_fb;
  fb->bo = bo;
  fb->format = gbm_bo_get_format(bo);

  uint32_t width, height, handles[4] = {0}, strides[4] = {0}, offsets[4] = {0};

  uint64_t modifiers[4] = {0};

  width = gbm_bo_get_width(bo);
  height = gbm_bo_get_height(bo);

#if defined(HAS_GBM_MODIFIERS)
  for (int i = 0; i < gbm_bo_get_plane_count(bo); i++)
  {
    handles[i] = gbm_bo_get_handle_for_plane(bo, i).u32;
    strides[i] = gbm_bo_get_stride_for_plane(bo, i);
    offsets[i] = gbm_bo_get_offset(bo, i);
    modifiers[i] = gbm_bo_get_modifier(bo);
  }
#else
  handles[0] = gbm_bo_get_handle(bo).u32;
  strides[0] = gbm_bo_get_stride(bo);
  memset(offsets, 0, 16);
#endif

  // Hades: DRM_FORMAT_MOD_LINEAR is 0, so the framebuffer of such a buffer is made without
  // saying how its lines lie. nvidia-drm takes a frame-packed frame only from a framebuffer
  // that says that they lie one after another (FramePackedBufferUsable() has asked the buffer).
  bool explicitLinear = false;
#if defined(HAS_GBM_MODIFIERS)
  explicitLinear = modifiers[0] == DRM_FORMAT_MOD_LINEAR && FramePackedByOffsets();
#endif
  // Hades: ... and a buffer made without modifiers (DRM_FORMAT_MOD_INVALID) is given none, which
  // the kernel takes: the first try below was refused for it, and the second one made it
  // (DRM_FB_MODIFIERS::Fit())
  const uint32_t flags = DRM_FB_MODIFIERS::Fit(modifiers, explicitLinear);
  if (flags && modifiers[0] != DRM_FORMAT_MOD_LINEAR)
    CLog::LogF(LOGDEBUG, "Using modifier: {}", DRMHELPERS::ModifierToString(modifiers[0]));

  int ret = drmModeAddFB2WithModifiers(m_fd, width, height, fb->format, handles, strides, offsets,
                                       modifiers, &fb->fb_id, flags);

  if (ret < 0)
  {
    ret = drmModeAddFB2(m_fd, width, height, fb->format, handles, strides, offsets, &fb->fb_id,
                        flags);

    if (ret < 0)
    {
      delete (fb);
      CLog::LogF(LOGDEBUG, "Failed to add framebuffer: {} ({})", strerror(errno), errno);
      return nullptr;
    }
  }

  gbm_bo_set_user_data(bo, fb, DrmFbDestroyCallback);

  return fb;
}

uint32_t CDRMUtils::DrmOpaqueFbGetFromBo(struct gbm_bo* bo)
{
  auto* fb = DrmFbGetFromBo(bo);
  if (!fb)
    return 0;
  if (fb->format == DRM_FORMAT_XRGB8888)
    return fb->fb_id;
  if (fb->format != DRM_FORMAT_ARGB8888)
    return 0;
  if (fb->opaque_fb_id)
    return fb->opaque_fb_id;

  // A separate opaque view preserves the ordinary GUI framebuffer and owns no
  // extra pixel storage. Never let scanout alpha blend a packed DV transport.
  uint32_t handles[4]{}, strides[4]{}, offsets[4]{};
  uint64_t modifiers[4]{};
  // Hades: a framebuffer made of a dumb buffer of the driver (drm_fb::own): the view of that buffer,
  // never of the small buffer of GBM that stands for it in Kodi's queue
  if (const drm_fb::Own* own = OwnFramebufferOf(bo))
  {
    handles[0] = own->handle;
    strides[0] = own->pitch;
    modifiers[0] = own->modifier;
    if (drmModeAddFB2WithModifiers(m_fd, own->width, own->height, DRM_FORMAT_XRGB8888, handles,
                                   strides, offsets, modifiers, &fb->opaque_fb_id,
                                   DRM_MODE_FB_MODIFIERS) != 0)
    {
      fb->opaque_fb_id = 0;
      CLog::LogF(LOGERROR, "Cannot create opaque transport framebuffer of a dumb buffer: {}",
                 strerror(errno));
    }
    return fb->opaque_fb_id;
  }
#if defined(HAS_GBM_MODIFIERS)
  const int planes = gbm_bo_get_plane_count(bo);
  if (planes < 1 || planes > 4)
    return 0;
  for (int i = 0; i < planes; ++i)
  {
    handles[i] = gbm_bo_get_handle_for_plane(bo, i).u32;
    strides[i] = gbm_bo_get_stride_for_plane(bo, i);
    offsets[i] = gbm_bo_get_offset(bo, i);
    modifiers[i] = gbm_bo_get_modifier(bo);
  }
#else
  handles[0] = gbm_bo_get_handle(bo).u32;
  strides[0] = gbm_bo_get_stride(bo);
#endif
  // Hades: a buffer made without modifiers (DRM_FORMAT_MOD_INVALID) is given none. With INVALID
  // in its modifiers and no flag the kernel refused this view ("bad fb modifier"), and native
  // Dolby Vision did not start, where the GUI framebuffer of the same buffer was made by its
  // second try (DRM_FB_MODIFIERS::Fit(); found by YBLOD on amdgpu)
  const uint32_t flags = DRM_FB_MODIFIERS::Fit(modifiers);
  const int result = drmModeAddFB2WithModifiers(
      m_fd, gbm_bo_get_width(bo), gbm_bo_get_height(bo), DRM_FORMAT_XRGB8888,
      handles, strides, offsets, modifiers, &fb->opaque_fb_id, flags);
  if (result != 0)
  {
    fb->opaque_fb_id = 0;
    CLog::LogF(LOGERROR, "Cannot create opaque transport framebuffer: {} (format {:#x}, modifier "
               "{:#x}, flags {:#x})",
               strerror(errno), gbm_bo_get_format(bo), modifiers[0], flags);
  }
  return fb->opaque_fb_id;
}

bool CDRMUtils::FindPreferredMode()
{
  if (m_mode)
    return true;

  for (int i = 0, area = 0; i < m_connector->GetModesCount(); i++)
  {
    drmModeModeInfo* current_mode = m_connector->GetModeForIndex(i);

    // Hades: not a mode with a 3D layout (a driver may copy the preferred mode into one):
    // such a mode is set only for what is drawn stereoscopically
    if (current_mode->flags & DRM_MODE_FLAG_3D_MASK)
      continue;

    if (current_mode->type & DRM_MODE_TYPE_PREFERRED)
    {
      m_mode = current_mode;
      // Hades: told without debug logging too, as the mode of the output where it was on is
      // (FindCrtc()): the mode Kodi starts in
      CLog::LogF(LOGINFO, "{} is off, or in a mode Kodi does not start in: Kodi starts in the mode "
                          "its display prefers, {}x{}{} @ {} Hz ({} kHz)",
                 m_connector->GetName(), m_mode->hdisplay, m_mode->vdisplay,
                 m_mode->flags & DRM_MODE_FLAG_INTERLACE ? "i" : "", m_mode->vrefresh,
                 m_mode->clock);
      break;
    }

    auto current_area = current_mode->hdisplay * current_mode->vdisplay;
    if (current_area > area)
    {
      m_mode = current_mode;
      area = current_area;
    }
  }

  if (!m_mode)
  {
    CLog::LogF(LOGDEBUG, "Failed to find preferred mode");
    return false;
  }

  return true;
}

bool CDRMUtils::FindGuiPlane(uint32_t format, uint64_t modifier)
{
  const auto output_format = std::ranges::find(m_output_formats, format, &outputformat::drm);

  if (output_format == m_output_formats.end())
  {
    CLog::LogF(LOGERROR, "Requested format {} for gui plane is not supported",
               DRMHELPERS::FourCCToString(format));
    return false;
  }

  const PlaneType plane_type = HasQuirk(QUIRK_NEEDSPRIMARY) ? PLANE_TYPE_PRIMARY : PLANE_TYPE_ANY;
  const RESOLUTION_INFO res = GetCurrentMode();

  if (m_crtc && m_gui_plane &&
      m_gui_plane->Check(res.iWidth, res.iHeight, format, modifier, m_crtc, plane_type))
  {
    CLog::LogF(LOGINFO,
               "Using existing gui plane [{}x{}] id:{}, format:{}, modifier:{}, crtc id:{}",
               res.iWidth, res.iHeight, m_gui_plane->GetId(), DRMHELPERS::FourCCToString(format),
               DRMHELPERS::ModifierToString(modifier), m_crtc->GetId());
    m_gui_plane->SetFormat(format);
    m_gui_plane->SetModifier(modifier);
    return true;
  }

  // This can only trigger during single-plane rendering, flip/flop between gui/video plane ownership
  if (m_crtc && !m_gui_plane && m_video_plane &&
      m_video_plane->Check(res.iWidth, res.iHeight, format, modifier, m_crtc, plane_type))
  {
    CLog::LogF(
        LOGINFO,
        "Adopting video plane as gui plane [{}x{}] id:{}, format:{}, modifier:{}, crtc id:{}",
        res.iWidth, res.iHeight, m_video_plane->GetId(), DRMHELPERS::FourCCToString(format),
        DRMHELPERS::ModifierToString(modifier), m_crtc->GetId());
    m_gui_plane = m_video_plane;
    m_gui_plane->SetFormat(format);
    m_gui_plane->SetModifier(modifier);
    m_video_plane = nullptr;
    return true;
  }

  for (auto& crtc : m_encoder->GetPossibleCrtcs(m_crtcs, m_crtc))
  {
    for (auto& plane : m_planes)
    {
      if (m_video_plane && m_video_plane->GetId() == plane.get()->GetId())
        continue;

      if (!plane->Check(res.iWidth, res.iHeight, format, modifier, crtc, plane_type))
        continue;

      plane->SetFormat(format);
      plane->SetModifier(modifier);
      m_old_crtc = m_crtc;
      m_crtc = crtc;
      if (m_video_plane)
        CLog::LogF(LOGWARNING, "gui plane moved, releasing live D2P video plane reservation");
      m_video_plane = nullptr;
      m_gui_plane = plane.get();
      CLog::LogF(LOGINFO, "Using gui plane [{}x{}] id:{}, format:{}, modifier:{}, crtc id:{}",
                 res.iWidth, res.iHeight, m_gui_plane->GetId(), DRMHELPERS::FourCCToString(format),
                 DRMHELPERS::ModifierToString(modifier), m_crtc->GetId());
      return true;
    }
  }

  CLog::LogF(LOGERROR, "Requested format {} and modifier {} for gui plane is not supported",
             DRMHELPERS::FourCCToString(format), DRMHELPERS::ModifierToString(modifier));

  return false;
}

bool CDRMUtils::FindVideoPlane(uint32_t format, uint64_t modifier)
{
  const auto output_format = std::ranges::find(m_output_formats, format, &outputformat::drm);

  if (output_format == m_output_formats.end())
  {
    CLog::LogF(LOGERROR, "Requested format {} for video plane is not supported",
               DRMHELPERS::FourCCToString(format));
    return false;
  }

  const PlaneType plane_type = HasQuirk(QUIRK_NEEDSPRIMARY) ? PLANE_TYPE_PRIMARY : PLANE_TYPE_ANY;
  const RESOLUTION_INFO res = GetCurrentMode();

  // Fast-path: the current gui plane already handles this format+modifier.
  // Flip ownership from gui to video in place, no plane search needed.
  if (m_crtc && m_gui_plane &&
      m_gui_plane->Check(res.iWidth, res.iHeight, format, modifier, m_crtc, plane_type))
  {
    CLog::LogF(LOGINFO,
               "Adopting gui plane as video plane [{}x{}] id:{}, format:{}, modifier:{}, "
               "crtc id:{}",
               res.iWidth, res.iHeight, m_gui_plane->GetId(), DRMHELPERS::FourCCToString(format),
               DRMHELPERS::ModifierToString(modifier), m_crtc->GetId());
    m_video_plane = m_gui_plane;
    m_video_plane->SetFormat(format);
    m_video_plane->SetModifier(modifier);
    m_gui_plane = nullptr;
    return true;
  }

  for (auto& crtc : m_encoder->GetPossibleCrtcs(m_crtcs, m_crtc))
  {
    for (auto& plane : m_planes)
    {
      if (!plane->Check(res.iWidth, res.iHeight, format, modifier, crtc, plane_type))
        continue;

      plane->SetFormat(format);
      plane->SetModifier(modifier);
      m_old_crtc = m_crtc;
      m_crtc = crtc;
      m_gui_plane = nullptr;
      m_video_plane = plane.get();
      CLog::LogF(LOGINFO, "Using video plane [{}x{}] id:{}, format:{}, modifier:{}, crtc id:{}",
                 res.iWidth, res.iHeight, m_video_plane->GetId(),
                 DRMHELPERS::FourCCToString(format), DRMHELPERS::ModifierToString(modifier),
                 m_crtc->GetId());
      return true;
    }
  }

  CLog::LogF(LOGERROR, "Requested format {} and modifier {} for video plane is not supported",
             DRMHELPERS::FourCCToString(format), DRMHELPERS::ModifierToString(modifier));

  return false;
}

bool CDRMUtils::FindVideoAndGuiPlane(uint32_t format,
                                     uint64_t modifier,
                                     uint64_t width,
                                     uint64_t height)
{
  if (m_gui_plane == nullptr)
    return false;

  for (auto& output_format : m_output_formats)
  {
    if (output_format.drm != m_gui_plane->GetFormat())
      continue;
    if (output_format.alpha < 8)
    {
      CLog::LogF(LOGWARNING, "GUI plane format {} cannot do alpha blending",
                 DRMHELPERS::FourCCToString(m_gui_plane->GetFormat()));
      m_video_plane = nullptr;
      return false;
    }
    break;
  }

  const PlaneType plane_type = HasQuirk(QUIRK_NEEDSPRIMARY) ? PLANE_TYPE_PRIMARY : PLANE_TYPE_ANY;
  const RESOLUTION_INFO res = GetCurrentMode();

  // check if current config already satisfies
  if (m_video_plane != nullptr)
  {
    if (m_video_plane == m_gui_plane)
      CLog::LogF(LOGERROR, "m_video_plane and m_gui_plane are identical");
    else if (m_video_plane->Check(width, height, format, modifier, m_crtc, PLANE_TYPE_ANY))
      return true;
  }

  for (auto& crtc : m_encoder->GetPossibleCrtcs(m_crtcs, m_crtc))
  {
    for (auto& gui_plane : m_planes)
    {
      if (!gui_plane->Check(res.iWidth, res.iHeight, m_gui_plane->GetFormat(),
                            m_gui_plane->GetModifier(), crtc, plane_type))
        continue;

      for (auto& video_plane : m_planes)
      {
        if (video_plane->GetId() == gui_plane->GetId() ||
            !video_plane->Check(width, height, format, modifier, crtc, PLANE_TYPE_ANY) ||
            !gui_plane->MoveOnTopOf(video_plane.get()))
          continue;

        gui_plane->SetFormat(m_gui_plane->GetFormat());
        gui_plane->SetModifier(m_gui_plane->GetModifier());
        video_plane->SetFormat(format);
        video_plane->SetModifier(modifier);

        m_old_crtc = m_crtc;
        m_crtc = crtc;

        m_gui_plane = gui_plane.get();
        m_video_plane = video_plane.get();

        CLog::LogF(LOGINFO,
                   "Using gui plane [{}x{}] id:{}, video plane [{}x{}] id:{} on "
                   "crtc id:{} for video format:{}, video modifier:{}",
                   res.iWidth, res.iHeight, m_gui_plane->GetId(), width, height,
                   m_video_plane->GetId(), m_crtc->GetId(), DRMHELPERS::FourCCToString(format),
                   DRMHELPERS::ModifierToString(modifier));
        return true;
      }
    }
  }

  CLog::LogF(LOGWARNING,
             "Cannot find a Video Plane [{}x{}] format:{}, modifier:{} "
             "together with a Gui Plane [{}x{}] format:{}, modifier:{}.",
             width, height, DRMHELPERS::FourCCToString(format),
             DRMHELPERS::ModifierToString(modifier), res.iWidth, res.iHeight,
             DRMHELPERS::FourCCToString(m_gui_plane->GetFormat()),
             DRMHELPERS::ModifierToString(m_gui_plane->GetModifier()));
  return false;
}

void CDRMUtils::PrintDrmDeviceInfo(drmDevicePtr device)
{
  std::string message;

  // clang-format off
  message.append(fmt::format("DRM Device Info:"));
  message.append(fmt::format("\n  available_nodes: {:#04x}", device->available_nodes));
  message.append("\n  nodes:");

  for (int i = 0; i < DRM_NODE_MAX; i++)
  {
    if (device->available_nodes & 1 << i)
      message.append(fmt::format("\n    nodes[{}]: {}", i, device->nodes[i]));
  }

  message.append(fmt::format("\n  bustype: {:#04x}", device->bustype));

  if (device->bustype == DRM_BUS_PCI)
  {
    message.append("\n    pci:");
    message.append(fmt::format("\n      domain: {:#04x}", device->businfo.pci->domain));
    message.append(fmt::format("\n      bus:    {:#02x}", device->businfo.pci->bus));
    message.append(fmt::format("\n      dev:    {:#02x}", device->businfo.pci->dev));
    message.append(fmt::format("\n      func:   {:#1}", device->businfo.pci->func));

    message.append("\n  deviceinfo:");
    message.append("\n    pci:");
    message.append(fmt::format("\n      vendor_id:    {:#04x}", device->deviceinfo.pci->vendor_id));
    message.append(fmt::format("\n      device_id:    {:#04x}", device->deviceinfo.pci->device_id));
    message.append(fmt::format("\n      subvendor_id: {:#04x}", device->deviceinfo.pci->subvendor_id));
    message.append(fmt::format("\n      subdevice_id: {:#04x}", device->deviceinfo.pci->subdevice_id));
  }
  else if (device->bustype == DRM_BUS_USB)
  {
    message.append("\n    usb:");
    message.append(fmt::format("\n      bus: {:#03x}", device->businfo.usb->bus));
    message.append(fmt::format("\n      dev: {:#03x}", device->businfo.usb->dev));

    message.append("\n  deviceinfo:");
    message.append("\n    usb:");
    message.append(fmt::format("\n      vendor:  {:#04x}", device->deviceinfo.usb->vendor));
    message.append(fmt::format("\n      product: {:#04x}", device->deviceinfo.usb->product));
  }
  else if (device->bustype == DRM_BUS_PLATFORM)
  {
    message.append("\n    platform:");
    message.append(fmt::format("\n      fullname: {}", device->businfo.platform->fullname));
  }
  else if (device->bustype == DRM_BUS_HOST1X)
  {
    message.append("\n    host1x:");
    message.append(fmt::format("\n      fullname: {}", device->businfo.host1x->fullname));
  }
  else
    message.append("\n    unhandled bus type");
  // clang-format on

  CLog::LogF(LOGDEBUG, "{}", message);
}

bool CDRMUtils::OpenDrm(bool needConnector, bool atomic)
{
  int numDevices = drmGetDevices2(0, nullptr, 0);
  if (numDevices <= 0)
  {
    CLog::LogF(LOGERROR, "No drm devices found: ({})", strerror(errno));
    return false;
  }

  CLog::LogF(LOGDEBUG, "drm devices found: {}", numDevices);

  std::vector<drmDevicePtr> devices(numDevices);

  int ret = drmGetDevices2(0, devices.data(), devices.size());
  if (ret < 0)
  {
    CLog::LogF(LOGERROR, "drmGetDevices2 return an error: ({})", strerror(errno));
    return false;
  }

  // With several graphics devices, the one that has the output which would be chosen among the
  // outputs of all of them is used, and not the first that has any (DRMOutputChoice.h). With one
  // device there is nothing to choose and it is opened as it always was; so is each of several
  // when none that Kodi can show itself with has an output that can be used.
  drmDevicePtr chosen = nullptr;
  m_deviceName.clear();
  m_otherOutputs.clear();
  m_otherDeviceNodes.clear();
  m_devicePosition = 0;
  m_lookAtStart = {};
  m_node.clear();
  m_otherDevicesPending = false;
  if (needConnector)
    m_atomicAsked = atomic;

  // (devices that have outputs to ask for: with one of them there is nothing to choose)
  const auto primaries = std::ranges::count_if(
      devices, [](const drmDevicePtr device)
      { return device && (device->available_nodes & 1 << DRM_NODE_PRIMARY); });
  if (needConnector && !m_useFirstDevice)
  {
    std::string asked = "Default";
    const auto settingsComponent = CServiceBroker::GetSettingsComponent();
    const auto settings = settingsComponent ? settingsComponent->GetSettings() : nullptr;
    if (settings)
      asked = settings->GetString(CSettings::SETTING_VIDEOSCREEN_MONITOR);
    // Hades: ... or the value that a monitor to be kept or not gives this start (SetStartChoice())
    asked = AskedAtStart(asked);

    // A pass that found no display leaves the last device that it tried open (it is tried again:
    // CDRMAtomic::InitDrm()). A device that is held open does not put its console back when
    // Look() closes it, so its display would stay off for this look as well: nothing is held
    // while the devices are looked at.
    m_connector = nullptr;
    m_connectors.clear();
    if (m_fd >= 0)
    {
      close(m_fd);
      m_fd = -1;
    }

    const std::vector<SurveyedDevice> found = Survey(devices, atomic);
    if (!found.empty())
    {
      const std::vector<std::vector<DRMOutput>> outputs = FitOutputs(found);
      // (Hades: without the displays that were not kept, where another one can be used)
      const int best = BestDevice(WithoutRefused(outputs, s_startExclude), asked);
      Tell(found, best);
      m_lookAtStart = AsLook(found);

      if (best >= 0)
      {
        chosen = found[best].device;
        m_deviceName = found[best].name;
        for (std::size_t i = 0; i < outputs.size(); ++i)
        {
          if (static_cast<int>(i) != best && !outputs[i].empty())
          {
            m_otherOutputs.emplace_back(outputs[i]);
            if (static_cast<int>(i) < best)
              ++m_devicePosition;
          }

          // A device that is not used and drives a display, whether Kodi could use it or not:
          // that display is turned off once Kodi is up (DisableOtherDevices()).
          if (static_cast<int>(i) != best &&
              std::ranges::any_of(found[i].outputs, [](const DRMOutput& o) { return o.usable; }))
            m_otherDeviceNodes.emplace_back(found[i].device->nodes[DRM_NODE_PRIMARY]);
        }
      }
    }
  }

  m_chosenAmongDevices = chosen != nullptr;
  // (their displays are turned off a while after Kodi is up: until then they are not opened
  // by anything else of Kodi, see OtherDevicesPending())
  m_otherDevicesPending = !m_otherDeviceNodes.empty();

  for (const auto device : devices)
  {
    if (!(device->available_nodes & 1 << DRM_NODE_PRIMARY))
      continue;

    if (chosen && device != chosen)
      continue;

    close(m_fd);
    m_fd = open(device->nodes[DRM_NODE_PRIMARY], O_RDWR | O_CLOEXEC);
    if (m_fd < 0)
      continue;

    if (needConnector)
    {
      auto resources = drmModeGetResources(m_fd);
      if (!resources)
        continue;

      m_connectors.clear();
      for (int i = 0; i < resources->count_connectors; i++)
        m_connectors.emplace_back(std::make_unique<CDRMConnector>(m_fd, resources->connectors[i]));

      drmModeFreeResources(resources);

      // With one device there was nothing to look at one by one: its outputs, as they were
      // read just now, are what this start saw, also when none of them can be used (Kodi then
      // shows itself on no output, and a display that comes later is one that was not there).
      // (Where the first of several devices that has a display is taken, the others were not
      // looked at: nothing is kept, see LookAtStart().)
      if (m_lookAtStart.Empty() && primaries == 1)
      {
        const std::string driver = DriverOf(m_fd);
        std::vector<DRMOutput> own;
        for (const auto& connector : m_connectors)
          own.emplace_back(Describe(*connector, driver, false));
        m_lookAtStart.nodes.emplace_back(device->nodes[DRM_NODE_PRIMARY]);
        m_lookAtStart.outputs.emplace_back(std::move(own));
        m_lookAtStart.read.push_back(true);
      }

      if (!FindConnector())
        continue;
    }

    m_node = device->nodes[DRM_NODE_PRIMARY];
    CLog::LogF(LOGDEBUG, "Opened device: {}", device->nodes[DRM_NODE_PRIMARY]);

    drmVersionPtr version = drmGetVersion(m_fd);
    m_driverName.clear();
    if (version)
    {
      // Hades: kept (DriverName())
      if (version->name)
        m_driverName = version->name;
      if (strcmp(version->name, "amdgpu") == 0)
        m_drm_quirks |= QUIRK_NEEDSPRIMARY;
      drmFreeVersion(version);
    }

    PrintDrmDeviceInfo(device);

    const char* renderPath = drmGetRenderDeviceNameFromFd(m_fd);

    if (!renderPath)
      renderPath = drmGetDeviceNameFromFd2(m_fd);

    if (!renderPath)
      renderPath = drmGetDeviceNameFromFd(m_fd);

    if (renderPath)
    {
      m_renderDevicePath = renderPath;
      close(m_renderFd);
      m_renderFd = open(renderPath, O_RDWR | O_CLOEXEC);
      if (m_renderFd >= 0)
        CLog::LogF(LOGDEBUG, "Opened render node: {}", renderPath);
    }

    drmFreeDevices(devices.data(), devices.size());
    return true;
  }

  drmFreeDevices(devices.data(), devices.size());
  return false;
}

bool CDRMUtils::InitDrm()
{
  if (m_fd < 0)
    return false;

  /* caps need to be set before allocating connectors, encoders, crtcs, and planes */
  int ret = drmSetClientCap(m_fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1);
  if (ret)
  {
    CLog::LogF(LOGERROR, "Failed to set universal planes capability: {}", strerror(errno));
    return false;
  }

  ret = drmSetClientCap(m_fd, DRM_CLIENT_CAP_STEREO_3D, 1);
  if (ret)
  {
    CLog::LogF(LOGERROR, "Failed to set stereo 3d capability: {}", strerror(errno));
    return false;
  }

#if defined(DRM_CLIENT_CAP_ASPECT_RATIO)
  ret = drmSetClientCap(m_fd, DRM_CLIENT_CAP_ASPECT_RATIO, 0);
  if (ret != 0)
    CLog::LogF(LOGERROR, "Aspect ratio capability is not supported: {}", strerror(errno));
#endif

  auto resources = drmModeGetResources(m_fd);
  if (!resources)
  {
    CLog::LogF(LOGERROR, "Failed to get drm resources: {}", strerror(errno));
    return false;
  }

  m_connectors.clear();
  for (int i = 0; i < resources->count_connectors; i++)
    m_connectors.emplace_back(std::make_unique<CDRMConnector>(m_fd, resources->connectors[i]));

  m_encoders.clear();
  for (int i = 0; i < resources->count_encoders; i++)
    m_encoders.emplace_back(std::make_unique<CDRMEncoder>(m_fd, resources->encoders[i]));

  m_crtcs.clear();
  for (int i = 0; i < resources->count_crtcs; i++)
    m_crtcs.emplace_back(std::make_unique<CDRMCrtc>(m_fd, resources->crtcs[i], i));

  drmModeFreeResources(resources);

  auto planeResources = drmModeGetPlaneResources(m_fd);
  if (!planeResources)
  {
    CLog::LogF(LOGERROR, "Failed to get drm plane resources: {}", strerror(errno));
    return false;
  }

  m_planes.clear();
  for (uint32_t i = 0; i < planeResources->count_planes; i++)
  {
    m_planes.emplace_back(std::make_unique<CDRMPlane>(m_fd, planeResources->planes[i]));
    m_planes[i]->FindModifiers();
  }

  drmModeFreePlaneResources(planeResources);

  if (!FindConnector())
    return false;

  if (!FindEncoder())
    return false;

  if (!FindCrtc())
    return false;

  if (!FindPreferredMode())
    return false;

  ret = drmSetMaster(m_fd);
  if (ret < 0)
  {
    CLog::LogF(LOGDEBUG, "Failed to set drm master, will try to authorize instead: {}",
               strerror(errno));

    drm_magic_t magic;

    ret = drmGetMagic(m_fd, &magic);
    if (ret < 0)
    {
      CLog::LogF(LOGERROR, "Failed to get drm magic: {}", strerror(errno));
      return false;
    }

    ret = drmAuthMagic(m_fd, magic);
    if (ret < 0)
    {
      CLog::LogF(LOGERROR, "Failed to authorize drm magic: {}", strerror(errno));
      return false;
    }

    CLog::LogF(LOGINFO, "Successfully authorized drm magic");
  }

  const PlaneType plane_type = HasQuirk(QUIRK_NEEDSPRIMARY) ? PLANE_TYPE_PRIMARY : PLANE_TYPE_ANY;
  const RESOLUTION_INFO res = GetCurrentMode();

  for (auto& plane : m_planes)
  {
    for (auto& format : m_output_formats)
    {
      if (!plane->Check(res.iWidth, res.iHeight, format.drm, DRM_FORMAT_MOD_INVALID, nullptr,
                        plane_type))
        continue;

      if (!format.active)
        format.active = true;

      for (uint64_t modifier : plane->GetModifiersForFormat(format.drm))
      {
        auto it = std::ranges::find(format.modifiers, modifier);
        if (it == format.modifiers.end())
          format.modifiers.push_back(modifier);
      }
    }
  }
  return true;
}

bool CDRMUtils::FindConnector()
{
  auto settingsComponent = CServiceBroker::GetSettingsComponent();
  if (!settingsComponent)
    return false;

  auto settings = settingsComponent->GetSettings();
  if (!settings)
    return false;

  // (Hades: or the value that a monitor to be kept or not gives this start, SetStartChoice())
  const std::string asked =
      AskedAtStart(settings->GetString(CSettings::SETTING_VIDEOSCREEN_MONITOR));
  const std::string device = m_deviceName.empty() ? DriverOf(m_fd) : m_deviceName;

  // The best of the outputs of this device, by the order that also chooses the device
  // (DRMOutputChoice.h): the one named in the settings; with none named, or with that one not
  // there, an HDMI output whose display takes Dolby Vision Standard, then any HDMI output, where
  // the TV normally is, then any other output, and last the panel of the machine itself and a
  // head-mounted display. (Hades: without the displays that were not kept, where another one can
  // be used.)
  std::vector<DRMOutput> outputs;
  for (const auto& connector : m_connectors)
    outputs.emplace_back(Describe(*connector, device, true));
  outputs = WithoutRefused({outputs}, s_startExclude).front();

  const int best = BestOutput(outputs, asked);

  if (asked != "Default" && (best < 0 || !IsAskedOutput(outputs[best], asked)))
    CLog::LogF(LOGDEBUG, "Failed to find specified connector: {}, trying default", asked);

  if (best < 0)
  {
    CLog::LogF(LOGDEBUG, "Failed to find connected connector");
    return false;
  }

  m_connector = m_connectors[best].get();

  CLog::LogF(LOGINFO, "Using connector: {}", m_connector->GetName());

  return true;
}

bool CDRMUtils::FindEncoder()
{
  auto encoder = std::ranges::find_if(
      m_encoders, [this](auto& enc) { return enc->GetEncoderId() == m_connector->GetEncoderId(); });

  if (encoder == m_encoders.end())
  {
    CLog::LogF(LOGDEBUG, "Failed to find encoder for connector id: {}",
               *m_connector->GetConnectorId());
    return false;
  }

  CLog::LogF(LOGINFO, "Using encoder: {}", encoder->get()->GetEncoderId());

  m_encoder = encoder->get();
  return true;
}

bool CDRMUtils::FindCrtc()
{
  for (auto& crtc : m_encoder->GetPossibleCrtcs(m_crtcs))
  {
    if (crtc->GetCrtcId() != m_encoder->GetCrtcId())
      continue;
    m_orig_crtc = crtc;
    m_crtc = m_orig_crtc;
    // (Hades: the output that it drives, which the end of Kodi gives it back with its mode)
    m_origConnectorId = *m_connector->GetConnectorId();
    // (Hades: and the picture that it showed, see RestoreOriginalMode())
    m_origFb = DescribeFb(m_orig_crtc->GetBufferId());
    // Hades: an output that was left in a mode with a 3D layout (by a Kodi that ended while it
    // showed 3D) is not taken to be in a mode: Kodi starts in the preferred one, which is one
    // of its list, as where the output has no mode (FindPreferredMode()).
    if (m_orig_crtc->GetModeValid() &&
        (m_orig_crtc->GetMode()->flags & DRM_MODE_FLAG_3D_MASK) != 0)
    {
      CLog::LogF(LOGINFO, "the output was left in a 3D mode: Kodi starts in the preferred mode");
    }
    // Hades: ... nor one that is on in a mode that the display does not list (a console that could
    // not read its EDID: AR glasses switched to 3D, lit in 640x480): no resolution would be the
    // desktop one (MODELIST::StartsInConsoleMode())
    else if (m_orig_crtc->GetModeValid() && !ConsoleModeListed(*m_orig_crtc->GetMode()))
    {
      const drmModeModeInfo* console = m_orig_crtc->GetMode();
      CLog::LogF(LOGINFO,
                 "{} is on (CRTC {}) in {}x{}{} @ {} Hz ({} kHz), a mode that its display does not "
                 "list (the console may not have read its EDID): Kodi starts in the mode the "
                 "display prefers",
                 m_connector->GetName(), m_crtc->GetCrtcId(), console->hdisplay, console->vdisplay,
                 console->flags & DRM_MODE_FLAG_INTERLACE ? "i" : "", console->vrefresh,
                 console->clock);
    }
    else if (m_orig_crtc->GetModeValid())
    {
      m_mode = m_orig_crtc->GetMode();
      // Hades: told without debug logging too. Kodi starts in the mode the console (or a Kodi
      // before) left the output in: a display that shows nothing in that mode shows nothing when
      // Kodi starts either, which with a TV connected at boot is the first thing to know (issue
      // #8). The kernel log says how the mode went out (nvidia-modeset: "Hades: head N ...").
      CLog::LogF(LOGINFO, "{} is on (CRTC {}) in {}x{}{} @ {} Hz ({} kHz), as the console or a Kodi "
                          "before left it: Kodi starts in that mode",
                 m_connector->GetName(), m_crtc->GetCrtcId(), m_mode->hdisplay, m_mode->vdisplay,
                 m_mode->flags & DRM_MODE_FLAG_INTERLACE ? "i" : "", m_mode->vrefresh,
                 m_mode->clock);
    }
    return true;
  }

  return false;
}

bool CDRMUtils::ConsoleModeListed(const drmModeModeInfo& console)
{
  std::vector<drmModeModeInfo> modes;
  modes.reserve(m_connector->GetModesCount());
  for (int i = 0; i < m_connector->GetModesCount(); ++i)
    modes.push_back(*m_connector->GetModeForIndex(i));
  return MODELIST::StartsInConsoleMode(console, modes,
                                       [this](drmModeModeInfo mode)
                                       { return GetResolutionInfo(&mode); });
}

CDRMUtils::OrigFb CDRMUtils::DescribeFb(uint32_t id) const
{
  OrigFb fb;
  drmModeFBPtr info = id ? drmModeGetFB(m_fd, id) : nullptr;
  if (info)
  {
    fb = {info->fb_id, info->width, info->height, info->pitch, info->bpp};
    if (info->handle)
    {
      // (GETFB gives a privileged caller a handle of the buffer, which is not wanted here)
      drm_gem_close close{};
      close.handle = info->handle;
      drmIoctl(m_fd, DRM_IOCTL_GEM_CLOSE, &close);
    }
    drmModeFreeFB(info);
  }
  return fb;
}

bool CDRMUtils::RestoreOriginalMode()
{
  if (!m_orig_crtc)
  {
    return false;
  }

  // Hades: the picture that the output showed when Kodi started may be gone. hades-picture shows the picture of the
  // start, or a notice, on each display in a buffer of its own until Kodi has put its own in its place, and then
  // frees it; its number may belong to another frame buffer by now. The console's own picture comes back when Kodi
  // closes the device (drm_lastclose()), so nothing is put back here (before, this asked for a frame buffer that was
  // no more, and logged an error).
  if (m_origFb.id != 0)
  {
    const OrigFb now = DescribeFb(m_origFb.id);
    if (now.id != m_origFb.id || now.width != m_origFb.width || now.height != m_origFb.height ||
        now.pitch != m_origFb.pitch || now.bpp != m_origFb.bpp)
    {
      CLog::LogF(LOGINFO,
                 "the picture that the output showed when Kodi started ({}x{}, frame buffer {}) is gone: it "
                 "is not put back, the console shows its own when Kodi closes the display",
                 m_origFb.width, m_origFb.height, m_origFb.id);
      return false;
    }
  }

  // Hades: an output that Kodi found in a mode with a 3D layout (see FindCrtc()) is not put
  // back into it, but into the same timing as a 2D mode: what is shown there next is a 2D
  // picture, which a display that is told of a 3D layout shows as two eyes. Any other mode is
  // put back as it was.
  drmModeModeInfo mode = *m_orig_crtc->GetMode();
  mode.flags &= ~DRM_MODE_FLAG_3D_MASK;

  // Hades: to the output that Kodi took over when it started, also when it moved to another one
  // since (CWinSystemGbm::ChangeScreen()): the mode is of that output
  uint32_t connector = m_origConnectorId ? m_origConnectorId : *m_connector->GetConnectorId();
  auto ret = drmModeSetCrtc(m_fd, m_orig_crtc->GetCrtcId(), m_orig_crtc->GetBufferId(),
                            m_orig_crtc->GetX(), m_orig_crtc->GetY(), &connector, 1, &mode);

  if (ret)
  {
    CLog::LogF(LOGERROR, "Failed to set original crtc mode");
    return false;
  }

  CLog::LogF(LOGDEBUG, "Set original crtc mode");

  return true;
}

bool CDRMUtils::KeepsAnyOutputOn() const
{
  return KeptOutputs().Any() || !m_soundKept.empty();
}

bool CDRMUtils::KeepsOutputOn(const std::string& node, const std::string& connector) const
{
  return KeptOutputs().Keeps(node, connector) || m_soundKept.contains({node, connector});
}

std::string CDRMUtils::KeptBy(const std::string& node,
                              const std::vector<std::string>& connectors) const
{
  bool byFile = false;
  bool bySound = false;
  for (const std::string& connector : connectors)
  {
    byFile = byFile || KeptOutputs().Keeps(node, connector);
    bySound = bySound || m_soundKept.contains({node, connector});
  }
  if (byFile && bySound)
    return "hades-keep-outputs; the sound in use";
  return bySound ? "the sound in use" : "hades-keep-outputs";
}

namespace
{
// Hades: "0000:01:00.0" for a device on PCI; empty for one that is not
std::string PciOf(int fd)
{
  drmDevicePtr device = nullptr;
  if (drmGetDevice2(fd, 0, &device) != 0 || !device)
    return {};
  std::string pci;
  if (device->bustype == DRM_BUS_PCI && device->businfo.pci)
    pci =
        fmt::format("{:04x}:{:02x}:{:02x}.{:x}", device->businfo.pci->domain,
                    device->businfo.pci->bus, device->businfo.pci->dev, device->businfo.pci->func);
  drmFreeDevice(&device);
  return pci;
}

// Hades: the EDID of a connector, from its property EDID (a blob that the driver keeps while a
// display is connected); empty when it has none
std::vector<uint8_t> EdidOf(int fd, const drmModeConnector& connector)
{
  std::vector<uint8_t> edid;
  for (int i = 0; i < connector.count_props && edid.empty(); i++)
  {
    drmModePropertyPtr property = drmModeGetProperty(fd, connector.props[i]);
    if (property && strcmp(property->name, "EDID") == 0 && connector.prop_values[i] != 0)
    {
      if (drmModePropertyBlobPtr blob =
              drmModeGetPropertyBlob(fd, static_cast<uint32_t>(connector.prop_values[i])))
      {
        const auto* data = static_cast<const uint8_t*>(blob->data);
        edid.assign(data, data + blob->length);
        drmModeFreePropertyBlob(blob);
      }
    }
    drmModeFreeProperty(property);
  }
  return edid;
}

KODI::UTILS::DisplayIdentity IdentityOf(const std::vector<uint8_t>& edid, const std::string& name)
{
  KODI::UTILS::DisplayIdentity identity = KODI::UTILS::IdentityOfEdid(edid);
  identity.model = EdidDisplayName(edid);
  identity.output = name;
  return identity;
}
} // unnamed namespace

KEEP_OUTPUTS::GraphicsDevice CDRMUtils::SurveyDevice(int fd, const std::string& node)
{
  KEEP_OUTPUTS::GraphicsDevice device;
  device.node = node;
  device.pci = PciOf(fd);
  drmModeResPtr resources = drmModeGetResources(fd);
  if (!resources)
    return device;
  // (the CRTC of an output, as TurnOffOtherDevice() finds it: asking for atomic modesetting
  // changes nothing else of this handle)
  const bool atomic = drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1) == 0;
  for (int i = 0; i < resources->count_connectors; i++)
  {
    drmModeConnectorPtr connector = drmModeGetConnectorCurrent(fd, resources->connectors[i]);
    if (!connector)
      continue;
    const char* type = drmModeGetConnectorTypeName(connector->connector_type);
    KEEP_OUTPUTS::GraphicsOutput output;
    output.name =
        std::string(type ? type : "unknown") + "-" + std::to_string(connector->connector_type_id);
    output.sound = type && KEEP_OUTPUTS::CarriesSound(type);
    output.connected = connector->connection == DRM_MODE_CONNECTED;
    if (output.connected)
    {
      const std::vector<uint8_t> edid = EdidOf(fd, *connector);
      output.identity = IdentityOf(edid, output.name);
      output.audio = KODI::UTILS::EdidCarriesAudio(edid);
      output.edid = edid;
    }
    const std::optional<uint64_t> atomicCrtc =
        atomic ? AtomicCrtcOf(fd, connector->connector_id) : std::nullopt;
    uint32_t encoderCrtc = 0;
    if (!atomicCrtc && connector->encoder_id != 0)
    {
      if (drmModeEncoderPtr encoder = drmModeGetEncoder(fd, connector->encoder_id))
      {
        encoderCrtc = encoder->crtc_id;
        drmModeFreeEncoder(encoder);
      }
    }
    output.lit = KEEP_OUTPUTS::CrtcOfOutput(atomicCrtc, encoderCrtc) != 0;
    device.outputs.push_back(std::move(output));
    drmModeFreeConnector(connector);
  }
  drmModeFreeResources(resources);
  return device;
}

KEEP_OUTPUTS::GraphicsDevice CDRMUtils::SurveyOwnDevice() const
{
  KEEP_OUTPUTS::GraphicsDevice device;
  device.node = m_node;
  device.pci = PciOf(m_fd);
  for (const auto& connector : m_connectors)
  {
    KEEP_OUTPUTS::GraphicsOutput output;
    output.name = connector->GetName();
    output.sound = KEEP_OUTPUTS::CarriesSound(connector->GetType());
    output.connected = connector->IsConnected();
    if (output.connected)
    {
      const std::vector<uint8_t> edid = connector->GetEDID();
      output.identity = IdentityOf(edid, output.name);
      output.audio = KODI::UTILS::EdidCarriesAudio(edid);
      output.edid = edid;
    }
    output.lit = connector->GetPropertyValue("CRTC_ID").value_or(0) != 0;
    device.outputs.push_back(std::move(output));
  }
  return device;
}

bool CDRMUtils::RefreshOtherOutputs()
{
  const auto readOf = [](CDRMConnector& connector)
  {
    KEEP_OUTPUTS::OutputRead read;
    read.name = connector.GetName();
    read.connected = connector.IsConnected();
    if (read.connected)
      read.edid = connector.GetEDID();
    return read;
  };
  std::vector<KEEP_OUTPUTS::OutputRead> before;
  std::vector<KEEP_OUTPUTS::OutputRead> now;
  for (const auto& connector : m_connectors)
  {
    // (Kodi's own output is probed by whoever asks after the event: CWinSystemGbm::RefreshModes())
    if (connector.get() == m_connector)
      continue;
    before.push_back(readOf(*connector));
    // (a read that fails leaves the connector as it was; the reads before it go once no other
    // thread can still be reading them: CDRMConnector::ForgetBefore())
    connector->Refresh();
    connector->ForgetBefore({});
    now.push_back(readOf(*connector));
  }

  const std::vector<std::string> changed = KEEP_OUTPUTS::OutputsChangedSince(before, now);
  for (const std::string& name : changed)
  {
    const auto read =
        std::ranges::find_if(now, [&name](const auto& r) { return r.name == name; });
    if (read->connected)
    {
      m_hotplugConnected.insert(name);
      CLog::LogF(LOGINFO,
                 "{}: after a hot-plug event {} has {} connected now (read again with a probe, as "
                 "every output of the device is after such an event): it is offered, and kept on "
                 "for its sound where that is in use",
                 m_node, name, IdentityOf(read->edid, name).Describe());
    }
    else
    {
      m_hotplugConnected.erase(name);
      CLog::LogF(LOGINFO, "{}: after a hot-plug event nothing is connected to {} any more", m_node,
                 name);
    }
  }
  if (!changed.empty())
    m_ownOutputsChanged = true;
  return !changed.empty();
}

std::vector<uint8_t> CDRMUtils::EdidOfSoundDisplay(const KODI::UTILS::DisplayIdentity& identity) const
{
  if (!identity.Known())
    return {};
  for (const auto& connector : m_connectors)
  {
    if (!connector->IsConnected())
      continue;
    std::vector<uint8_t> edid = connector->GetEDID();
    if (KODI::UTILS::SameDisplay(identity, IdentityOf(edid, connector->GetName())))
      return edid;
  }
  for (const auto& survey : m_otherSurveys)
  {
    for (const auto& output : survey.outputs)
    {
      if (output.connected && !output.edid.empty() &&
          KODI::UTILS::SameDisplay(identity, output.identity))
        return output.edid;
    }
  }
  return {};
}

bool CDRMUtils::LightOthersForSound()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  return settings && settings->GetBool(CSettings::SETTING_AUDIOOUTPUT_HADESLIGHTFORSOUND);
}

void CDRMUtils::DecideSoundOutputs(const std::vector<KEEP_OUTPUTS::GraphicsDevice>& others)
{
  uint64_t generation = 0;
  const std::vector<KODI::UTILS::SoundOutput> sound =
      KODI::UTILS::CSoundOutputsInUse::Get(generation);
  m_soundGeneration = generation;
  m_ownOutputsChanged = false;

  std::vector<KEEP_OUTPUTS::GraphicsDevice> devices{SurveyOwnDevice()};
  devices.insert(devices.end(), others.begin(), others.end());
  const KEEP_OUTPUTS::SoundDecision decision =
      KEEP_OUTPUTS::OutputsForSound(sound, generation != 0, devices,
                                    {m_node, m_connector ? m_connector->GetName() : std::string()},
                                    LightOthersForSound(), &KeptOutputs());

  // (what is kept is what the decision says now: KEEP_OUTPUTS::NextSoundKept())
  const KEEP_OUTPUTS::SoundKeptChange change = KEEP_OUTPUTS::NextSoundKept(m_soundKept, decision);
  m_soundKept = change.kept;
  for (const auto& [node, output] : change.dropped)
  {
    if (node == m_node)
      std::erase(m_soundBringBack, output);
    // (the output that Kodi draws on is on anyway)
    if (node == m_node && m_connector && output == m_connector->GetName())
      continue;
    m_soundDropped.insert(node);
    CLog::LogF(LOGINFO,
               "{}: {} no longer carries the sound in use: it goes off as an output that Kodi does "
               "not use, unless hades-keep-outputs keeps it on",
               node, output);
  }

  bool otherKept = false;
  for (const KEEP_OUTPUTS::SoundKeep& keep : decision.keep)
  {
    // (the output that Kodi draws on is on anyway, and said only when nothing else is; it is kept
    // all the same, for a move to another output, which leaves it: PlanOutputMove())
    const bool kodis = keep.node == m_node && m_connector && keep.output == m_connector->GetName();
    otherKept = otherKept || !kodis;
    if (kodis || std::ranges::find(change.added, KEEP_OUTPUTS::OutputKey{keep.node, keep.output}) ==
                     change.added.end())
      continue;
    CLog::LogF(LOGINFO, "{}: {} ({}) stays on for {}", keep.node, keep.output,
               keep.display.Known() ? keep.display.Describe() : "no display known",
               StringUtils::Join(keep.why, "; "));
  }
  if (decision.notes != m_soundNotesTold)
  {
    for (const std::string& note : decision.notes)
      CLog::LogF(LOGINFO, "{}", note);
    m_soundNotesTold = decision.notes;
  }
  if (!otherKept && decision.notes.empty() && !sound.empty())
    CLog::LogF(LOGINFO,
               "the sound in use is on the output that Kodi draws on ({}): no other "
               "output is kept on for it",
               m_connector ? m_connector->GetName() : "none");
}

bool CDRMUtils::SoundOutputsChanged() const
{
  // (a change of "Keep the display of the audio output on" moves the generation too:
  // CSoundOutputsInUse::Touch(), so that the setting is not read at each commit)
  // (Hades, issue #43: and an output of this device whose display came, went or changed since:
  // RefreshOtherOutputs())
  return KEEP_OUTPUTS::DecideSoundAgain(m_otherOutputsDone,
                                        KODI::UTILS::CSoundOutputsInUse::Generation(),
                                        m_soundGeneration, m_ownOutputsChanged);
}

bool CDRMUtils::SoundWaitOver() const
{
  return m_soundWaitSince && std::chrono::steady_clock::now() - *m_soundWaitSince >= SOUND_WAIT;
}

bool CDRMUtils::WaitsForSoundOutputs()
{
  // (30 s at most: then every output that can carry sound and has a display stays on, which is
  // what KEEP_OUTPUTS::OutputsForSound() keeps while the engine has said nothing)
  if (m_otherOutputsDone || KODI::UTILS::CSoundOutputsInUse::Generation() != 0 || SoundWaitOver())
    return false;
  if (!m_soundWaitSince)
  {
    m_soundWaitSince = std::chrono::steady_clock::now();
    CLog::LogF(LOGINFO, "the audio engine has not said yet which audio output it uses: the outputs "
                        "that Kodi does not use are turned off once it has (30 s at most)");
  }
  return true;
}

void CDRMUtils::DecideSoundBeforeMove()
{
  if (m_otherOutputsDone)
  {
    if (SoundOutputsChanged())
      ReconsiderSoundOutputs();
    return;
  }
  // (as the turning off of the outputs that Kodi does not use waits: WaitsForSoundOutputs())
  if (KODI::UTILS::CSoundOutputsInUse::Generation() == 0 && !SoundWaitOver())
  {
    if (!m_moveBeforeSoundTold)
      CLog::LogF(LOGINFO, "the audio engine has not said yet which audio output it uses: in this "
                          "move, only hades-keep-outputs keeps outputs on");
    m_moveBeforeSoundTold = true;
    return;
  }
  // The other devices are asked what they drive and closed: nothing of them was turned off yet,
  // and DisableOtherDevices() opens them again, and decides again with them, when it does.
  std::vector<KEEP_OUTPUTS::GraphicsDevice> others;
  for (const std::string& node : m_otherDeviceNodes)
  {
    const int fd = open(node.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0)
      continue;
    others.push_back(SurveyDevice(fd, node));
    close(fd);
  }
  DecideSoundOutputs(others);
}

void CDRMUtils::QueueSoundBringBack(CDRMConnector& connector, const char* why)
{
  const std::string output = connector.GetName();
  if (std::ranges::find(m_soundBringBack, output) != m_soundBringBack.end())
    return;
  m_soundBringBack.push_back(output);
  CLog::LogF(LOGINFO,
             "{}: {} carries the sound in use, but {}: it is lit again in the next commit that "
             "changes a display mode anyway (a video that changes it), or when Kodi starts again; "
             "the user is told, once in this run",
             m_node, output, why);
  // (once for each output in a run: the notification is for a change that the user should know
  // of, not for each time the same output goes off and comes back)
  if (!m_soundBringBackTold.insert(output).second)
    return;
  const std::string display =
      connector.IsConnected() ? IdentityOf(connector.GetEDID(), output).Describe() : output;
  CGUIDialogKaiToast::QueueNotification(
      CGUIDialogKaiToast::Info,
      CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(292),
      StringUtils::Format(CGUIUtils::GetHadesString(61010, 52440), display), 10000);
}

void CDRMUtils::ReconsiderSoundOutputs()
{
  // The other devices as they are now where Kodi holds them (it turned outputs off there), else
  // as they were found: one that Kodi does not hold is not opened again, because closing it gives
  // it back to the console (DisableOtherDevices()), and nothing was turned off on it.
  for (auto& survey : m_otherSurveys)
  {
    const auto held = std::ranges::find(m_otherDeviceFdNodes, survey.node);
    if (held != m_otherDeviceFdNodes.end())
      survey = SurveyDevice(m_otherDeviceFds[held - m_otherDeviceFdNodes.begin()], survey.node);
  }
  const std::set<std::pair<std::string, std::string>> before = m_soundKept;
  DecideSoundOutputs(m_otherSurveys);

  std::set<std::string> giveBack;
  for (const auto& [node, output] : m_soundKept)
  {
    if (before.contains({node, output}))
      continue;
    if (node == m_node)
    {
      // An output of this device that Kodi turned off has no mode and nothing on it any more.
      // Lighting it again is a mode set of another CRTC, which can change the mode of Kodi's own
      // output too (where the two share a clock or the bandwidth of the device): it is done only
      // in a commit that changes a mode anyway (CDRMAtomic::BringBack()), never in one of its own.
      // Until then the user is told, once. Without that (legacy modesetting) it is on again when
      // Kodi starts again (the console lights it when Kodi ends, and its sound is in use then).
      const auto connector = std::ranges::find_if(m_connectors, [&output](const auto& c)
                                                  { return c->GetName() == output; });
      if (connector == m_connectors.end() ||
          (*connector)->GetPropertyValue("CRTC_ID").value_or(0) != 0)
        continue;
      if (!BringsBackOutputs())
      {
        CLog::LogF(LOGWARNING,
                   "{}: {} carries the sound in use now, but it was turned off when Kodi came up "
                   "and this device is not driven with atomic modesetting: it is on again, and "
                   "kept on, once Kodi starts again",
                   node, output);
        continue;
      }
      QueueSoundBringBack(*connector->get(), m_hotplugConnected.contains(output)
                                                 ? "its display was plugged in while Kodi ran"
                                                 : "it was turned off when Kodi came up");
      continue;
    }
    // (only where Kodi holds the device, and the output drives nothing now)
    const auto survey =
        std::ranges::find_if(m_otherSurveys, [&node](const auto& s) { return s.node == node; });
    if (std::ranges::find(m_otherDeviceFdNodes, node) == m_otherDeviceFdNodes.end() ||
        survey == m_otherSurveys.end())
      continue;
    const auto it = std::ranges::find_if(survey->outputs,
                                         [&output](const auto& o) { return o.name == output; });
    if (it != survey->outputs.end() && !it->lit)
      giveBack.insert(node);
  }

  // (an output of another device that may have been turned off: that device is given back to the
  // console, which lights its outputs as it does when Kodi ends, and the ones that are not kept on
  // are turned off again)
  for (const std::string& node : giveBack)
  {
    const auto held = std::ranges::find(m_otherDeviceFdNodes, node);
    const std::size_t at = held - m_otherDeviceFdNodes.begin();
    close(m_otherDeviceFds[at]);
    m_otherDeviceFds.erase(m_otherDeviceFds.begin() + at);
    m_otherDeviceFdNodes.erase(held);
    const int fd = open(node.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0)
    {
      CLog::LogF(LOGWARNING, "{}: {}: its outputs stay as the console has them", node,
                 strerror(errno));
      continue;
    }
    CLog::LogF(LOGINFO,
               "{}: an output of it carries the sound in use now: the console has the device "
               "back, and its outputs that are not kept on are turned off again",
               node);
    TurnOffOtherDevice(node, fd);
  }

  // (an output of another device that Kodi holds, which no longer carries the sound in use: turned
  // off there as the outputs that Kodi does not use are; those of this device go off with the next
  // commit, CDRMAtomic::DisableOtherOutputs(): TakeOwnSoundDropped())
  for (const std::string& node : m_soundDropped)
  {
    if (node == m_node || giveBack.contains(node))
      continue;
    const auto held = std::ranges::find(m_otherDeviceFdNodes, node);
    if (held != m_otherDeviceFdNodes.end())
      TurnOffOtherDevice(node, m_otherDeviceFds[held - m_otherDeviceFdNodes.begin()], true);
  }
  std::erase_if(m_soundDropped, [this](const std::string& node) { return node != m_node; });
}

bool CDRMUtils::CanReflectY(CDRMPlane* plane)
{
  return plane && plane->SupportsPropertyBit("rotation", "rotate-0") &&
         plane->SupportsPropertyBit("rotation", "reflect-y");
}

uint64_t CDRMUtils::PlaneRotation() const
{
  return DRM_MODE_ROTATE_0 | (m_reflectY ? DRM_MODE_REFLECT_Y : 0);
}

bool CDRMUtils::TakeOwnSoundDropped()
{
  return m_soundDropped.erase(m_node) != 0;
}

void CDRMUtils::ReportKeptOutputs()
{
  if (m_keepReported || !KeptOutputs().Any())
    return;
  m_keepReported = true;

  // (the outputs of this device, and those of the other ones that DisableOtherDevices() looked at)
  std::vector<std::pair<std::string, std::string>> seen = std::move(m_keepSeen);
  m_keepSeen.clear();
  for (const auto& connector : m_connectors)
  {
    const std::string name = connector->GetName();
    seen.emplace_back(m_node, name);
    if (connector.get() != m_connector && KeptOutputs().Keeps(m_node, name) &&
        connector->GetPropertyValue("CRTC_ID").value_or(0) == 0)
      CLog::LogF(LOGINFO, "{}: {} (hades-keep-outputs) drives nothing now ({}): nothing to keep on",
                 m_node, name, connector->IsConnected() ? "connected" : "nothing connected");
  }

  const std::vector<std::string> unmatched = KeptOutputs().Unmatched(seen);
  if (unmatched.empty())
    return;
  std::string outputs;
  for (const auto& [node, name] : seen)
    outputs +=
        (outputs.empty() ? "" : ", ") + KEEP_OUTPUTS::CKeepOutputs::CardOfNode(node) + "-" + name;
  for (const std::string& entry : unmatched)
    CLog::LogF(LOGWARNING,
               "hades-keep-outputs: \"{}\" names none of the outputs of the graphics devices that "
               "drive a display ({}): nothing is kept on for it",
               entry, outputs.empty() ? "none" : outputs);
}

void CDRMUtils::DisableOtherDevices()
{
  // Hades: a later turning off (after a change of mode) has the decision of the first, unless the
  // audio engine has said other outputs since (ReconsiderSoundOutputs())
  if (m_otherOutputsDone)
  {
    if (SoundOutputsChanged())
      ReconsiderSoundOutputs();
    return;
  }

  // Each device is opened, and asked what it drives, before anything is turned off: the outputs
  // that carry the sound in use are decided with all of them (DecideSoundOutputs()).
  std::vector<std::pair<std::string, int>> opened;
  m_otherSurveys.clear();
  for (const std::string& node : m_otherDeviceNodes)
  {
    // Nothing else has that device open (Kodi runs without a display server), so this is its
    // master, which turning its outputs off takes.
    const int fd = open(node.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0)
    {
      CLog::LogF(LOGWARNING, "{}: {}", node, strerror(errno));
      continue;
    }
    opened.emplace_back(node, fd);
    m_otherSurveys.push_back(SurveyDevice(fd, node));
  }
  DecideSoundOutputs(m_otherSurveys);
  m_otherOutputsDone = true;
  m_soundDropped.clear(); // (everything not kept goes off now)

  for (const auto& [node, fd] : opened)
    TurnOffOtherDevice(node, fd);

  m_otherDeviceNodes.clear();
  m_otherDevicesPending = false;
}

void CDRMUtils::TurnOffOtherDevice(const std::string& node, int fd, bool held)
{
  int off = 0;
  int kept = 0;
  int byUser = 0; // Hades: outputs left on for their sound (hades-keep-outputs, the sound in use)
  std::string keptOn; // (Hades: their names, for the log)
  std::vector<std::string> keptNamesAll; // (Hades: ... one by one, for KeptBy())
  int refused = 0; // why the driver refused, the last time it did
  if (drmModeResPtr resources = drmModeGetResources(fd))
  {
    // Hades: the CRTCs that drive an output kept on for its sound. Only asked when any output is
    // kept on, so that nothing is read from the device otherwise: the question is of the state
    // that the driver already has (drmModeGetConnectorCurrent() does not probe the display).
    // (Hades: the CRTC of such an output is the one that its atomic state names, as the driver
    // tells it to a client that asks for atomic modesetting, which takes nothing else of this
    // handle: the outputs are turned off below with the legacy call as before. Where the
    // driver has no atomic modesetting, the CRTC of the encoder of the output, which a driver
    // may leave unnamed: the output is then said not to be kept, KEEP_OUTPUTS::CrtcOfOutput().)
    std::set<uint32_t> keep;
    std::map<uint32_t, std::string> keptNames;
    if (KeepsAnyOutputOn())
    {
      const bool atomic = drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1) == 0;
      for (int i = 0; i < resources->count_connectors; i++)
      {
        drmModeConnectorPtr connector = drmModeGetConnectorCurrent(fd, resources->connectors[i]);
        if (!connector)
          continue;
        const char* type = drmModeGetConnectorTypeName(connector->connector_type);
        const std::string name = std::string(type ? type : "unknown") + "-" +
                                 std::to_string(connector->connector_type_id);
        m_keepSeen.emplace_back(node, name);
        if (KeepsOutputOn(node, name))
        {
          const std::optional<uint64_t> atomicCrtc =
              atomic ? AtomicCrtcOf(fd, connector->connector_id) : std::nullopt;
          uint32_t encoderCrtc = 0;
          if (!atomicCrtc && connector->encoder_id != 0)
          {
            if (drmModeEncoderPtr encoder = drmModeGetEncoder(fd, connector->encoder_id))
            {
              encoderCrtc = encoder->crtc_id;
              drmModeFreeEncoder(encoder);
            }
          }
          const uint32_t crtc = KEEP_OUTPUTS::CrtcOfOutput(atomicCrtc, encoderCrtc);
          if (crtc != 0)
          {
            keep.insert(crtc);
            keptNames[crtc] += (keptNames[crtc].empty() ? "" : ", ") + name;
            keptNamesAll.push_back(name);
          }
          else
            CLog::LogF(LOGINFO, "{}: {} ({}) drives nothing now ({}, {}): nothing to keep on", node,
                       name, KeptBy(node, {name}),
                       connector->connection == DRM_MODE_CONNECTED ? "connected"
                                                                   : "nothing connected",
                       atomicCrtc ? "no CRTC in its atomic state"
                                  : (atomic ? "the driver does not tell its CRTC"
                                            : "no CRTC through its encoder"));
        }
        drmModeFreeConnector(connector);
      }
    }

    for (int i = 0; i < resources->count_crtcs; i++)
    {
      drmModeCrtcPtr crtc = drmModeGetCrtc(fd, resources->crtcs[i]);
      const bool on = crtc && crtc->mode_valid;
      drmModeFreeCrtc(crtc);
      if (!on)
        continue;

      // Hades: left as it is, lit, for the sound of its display
      if (keep.count(resources->crtcs[i]) != 0)
      {
        ++byUser;
        keptOn += (keptOn.empty() ? "" : ", ") + keptNames[resources->crtcs[i]];
        continue;
      }

      // (a CRTC with no framebuffer and no mode drives nothing: its display goes to standby)
      if (drmModeSetCrtc(fd, resources->crtcs[i], 0, 0, 0, nullptr, 0, nullptr) == 0)
      {
        ++off;
      }
      else
      {
        refused = errno;
        ++kept;
      }
    }
    drmModeFreeResources(resources);
  }

  if (byUser > 0)
    CLog::LogF(LOGINFO, "{}: {} stay(s) on as it was, for its sound ({})", node, keptOn,
               KeptBy(node, keptNamesAll));

  // (Hades: a device that Kodi holds already: ReconsiderSoundOutputs())
  if (held)
  {
    if (off > 0 || kept > 0)
      CLog::LogF(LOGINFO, "{}: turned off {} output(s) that Kodi does not use{}", node, off,
                 kept > 0 ? "; another stays on, the driver refused" : "");
    return;
  }

  if (off > 0 || byUser > 0)
  {
    // Held open: when the last one to have a device open closes it, the kernel puts its
    // console back on it, and the display with it. That is what happens when Kodi ends.
    // (Hades: also with outputs that stay on, so that the device is in the state it was left.)
    if (off > 0)
      CLog::LogF(LOGINFO, "{}: turned off {} output(s) that Kodi does not use{}", node, off,
                 kept > 0 ? "; another stays on, the driver refused" : "");
    m_otherDeviceFds.emplace_back(fd);
    m_otherDeviceFdNodes.emplace_back(node);
  }
  else
  {
    if (kept > 0)
      CLog::LogF(LOGWARNING, "{}: its outputs stay on, the driver refused: {}", node,
                 strerror(refused));
    close(fd);
  }
}

void CDRMUtils::DestroyDrm()
{
  // (their displays come on again with the console: see DisableOtherDevices())
  for (const int fd : m_otherDeviceFds)
    close(fd);
  m_otherDeviceFds.clear();
  m_otherDeviceFdNodes.clear();
  m_otherDeviceNodes.clear();
  m_otherDevicesPending = false;

  RestoreOriginalMode();

  if (drmAuthMagic(m_fd, 0) == EINVAL)
    drmDropMaster(m_fd);

  close(m_renderFd);
  close(m_fd);

  m_connector = nullptr;
  m_encoder = nullptr;
  m_crtc = nullptr;
  m_orig_crtc = nullptr;
  m_video_plane = nullptr;
  m_gui_plane = nullptr;
  m_moveFrom = nullptr;
}

RESOLUTION_INFO CDRMUtils::GetResolutionInfo(drmModeModeInfoPtr mode)
{
  RESOLUTION_INFO res;
  res.iScreenWidth = mode->hdisplay;
  res.iScreenHeight = mode->vdisplay;

  // Frame packing scans out both eyes plus an active-space gap, i.e.
  // (vdisplay + vtotal) lines. The kernel doubles the CRTC timing to match.
  if (mode->flags & DRM_MODE_FLAG_3D_MASK)
    res.iScreenHeight = STEREO::ScanoutHeight(StereoModeOf(*mode));

  res.iWidth = res.iScreenWidth;
  res.iHeight = res.iScreenHeight;

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();

  // limitguisize should only apply if Direct-to-Plane is configured.
  //! @todo we are forced to check settings to detect D2P status, but this is brittle.
  const int limit = settings->GetBool(CSettings::SETTING_VIDEOPLAYER_USEPRIMEDECODER) &&
                            settings->GetInt(CSettings::SETTING_VIDEOPLAYER_USEPRIMERENDERER) == 0
                        ? settings->GetInt(SETTING_VIDEOSCREEN_LIMITGUISIZE)
                        : 0;
  // Hades: not in a mode with a 3D layout: its GUI is drawn at the size it scans out, where the eyes
  // and the gap between them are counted in lines of the screen (iBlanking, StereoCorrection)
  if (limit > 0 && !(mode->flags & DRM_MODE_FLAG_3D_MASK))
  {
    switch (limit)
    {
      case 1: // 720p
        res.iWidth = 1280;
        res.iHeight = 720;
        break;
      case 2: // 1080p / 720p (>30hz)
        res.iWidth = mode->vrefresh > 30 ? 1280 : 1920;
        res.iHeight = mode->vrefresh > 30 ? 720 : 1080;
        break;
      case 3: // 1080p
        res.iWidth = 1920;
        res.iHeight = 1080;
        break;
      case 4: // Unlimited / 1080p (>30hz)
        res.iWidth = mode->vrefresh > 30 ? 1920 : res.iScreenWidth;
        res.iHeight = mode->vrefresh > 30 ? 1080 : res.iScreenHeight;
        break;
    }
    // the limit caps the line count; the width follows the mode's aspect ratio, so non-16:9 and
    // pixel-repeated SD modes are not stretched or squashed, and the GUI is never enlarged
    const double scale = std::min(1.0, static_cast<double>(res.iHeight) / res.iScreenHeight);
    res.iWidth = static_cast<int>(std::lround(res.iScreenWidth * scale));
    res.iHeight = static_cast<int>(std::lround(res.iScreenHeight * scale));
  }

  if (mode->htotal > 0 && mode->vtotal > 0)
  {
    double numerator = mode->clock * 1000.0;
    double denominator = static_cast<double>(mode->vtotal) * mode->htotal;

    if (mode->flags & DRM_MODE_FLAG_INTERLACE)
      denominator /= 2;
    if (mode->flags & DRM_MODE_FLAG_DBLSCAN)
      denominator *= 2;
    if (mode->vscan > 1)
      denominator *= mode->vscan;

    res.fRefreshRate = numerator / denominator;
  }
  else
    res.fRefreshRate = mode->vrefresh;
  res.iSubtitles = res.iHeight;
  res.fPixelRatio = 1.0f;
  res.bFullScreen = true;

  if (mode->flags & DRM_MODE_FLAG_3D_MASK)
  {
    // No mode of the list is one of these (GetModes()): this is the mode that is set for
    // what is drawn stereoscopically (GetModeInfo()).
    res.dwFlags = mode->flags & DRM_MODE_FLAG_INTERLACE ? D3DPRESENTFLAG_INTERLACED
                                                        : D3DPRESENTFLAG_PROGRESSIVE;

    // The 3D layout is a masked enum, not independent bits (TOP_AND_BOTTOM is
    // 7<<14 and shares bit 14 with FRAME_PACKING 1<<14), so match the whole field.
    switch (STEREO::LayoutOf(mode->flags))
    {
      case STEREO::Layout::TOP_AND_BOTTOM:
        // Half layout: each eye is sent at half height and displayed full height,
        // so its pixels are twice as tall. CGraphicContext trusts the stored ratio
        // for a natively flagged 3D mode, so it has to be set here.
        res.dwFlags |= D3DPRESENTFLAG_MODE3DTB;
        res.fPixelRatio = 0.5f;
        break;
      case STEREO::Layout::SIDE_BY_SIDE_HALF:
        res.dwFlags |= D3DPRESENTFLAG_MODE3DSBS;
        res.fPixelRatio = 2.0f;
        break;
      case STEREO::Layout::FRAME_PACKING:
        // Two full-size eyes stacked with an active-space gap: a top-and-bottom
        // layout whose right eye sits at iHeight + iBlanking (StereoCorrection).
        res.dwFlags |= D3DPRESENTFLAG_MODE3DTB;
        res.iBlanking = STEREO::ActiveSpace(StereoModeOf(*mode));
        break;
      default:
        break;
    }
  }
  else if (mode->flags & DRM_MODE_FLAG_INTERLACE)
    res.dwFlags = D3DPRESENTFLAG_INTERLACED;
  else
    res.dwFlags = D3DPRESENTFLAG_PROGRESSIVE;

  res.strMode =
      StringUtils::Format("{}x{}{} @ {:.6f} Hz", res.iScreenWidth, res.iScreenHeight,
                          res.dwFlags & D3DPRESENTFLAG_INTERLACED ? "i" : "", res.fRefreshRate);
  return res;
}

RESOLUTION_INFO CDRMUtils::GetCurrentMode()
{
  return GetResolutionInfo(m_mode);
}

std::vector<RESOLUTION_INFO> CDRMUtils::GetModes()
{
  std::vector<RESOLUTION_INFO> resolutions;
  resolutions.reserve(m_connector->GetModesCount());

  for (auto i = 0; i < m_connector->GetModesCount(); i++)
  {
    drmModeModeInfoPtr mode = m_connector->GetModeForIndex(i);

    // A mode with a 3D layout is the timing of a mode of this list sent another way: it is
    // not one to choose for the GUI or for a video by its size and its refresh rate, and
    // the display shows what it is given in it as two eyes. Such a mode is set only for
    // what Kodi draws stereoscopically (CWinSystemGbm::GetStereoOutputMode()). strId stays
    // the connector mode index (SetMode() looks the mode up by it), so skip without
    // renumbering.
    if (mode->flags & DRM_MODE_FLAG_3D_MASK)
      continue;

    RESOLUTION_INFO res = GetResolutionInfo(mode);
    res.strId = std::to_string(i);
    resolutions.push_back(res);
  }

  return resolutions;
}

std::vector<STEREO::Mode> CDRMUtils::GetStereoModes() const
{
  std::vector<STEREO::Mode> modes;
  if (!m_connector)
    return modes;

  modes.reserve(m_connector->GetModesCount());
  for (int i = 0; i < m_connector->GetModesCount(); i++)
    modes.push_back(StereoModeOf(*m_connector->GetModeForIndex(i)));
  return modes;
}

int CDRMUtils::GetPreferredModeIndex() const
{
  if (!m_connector)
    return -1;
  for (int i = 0; i < m_connector->GetModesCount(); i++)
  {
    const drmModeModeInfo* mode = m_connector->GetModeForIndex(i);
    if (mode && (mode->type & DRM_MODE_TYPE_PREFERRED) &&
        STEREO::LayoutOf(mode->flags) == STEREO::Layout::NONE)
      return i;
  }
  return -1;
}

bool CDRMUtils::GetModeInfo(int index, RESOLUTION_INFO& info)
{
  if (!m_connector || index < 0 || index >= m_connector->GetModesCount())
    return false;

  info = GetResolutionInfo(m_connector->GetModeForIndex(index));
  info.strId = std::to_string(index);
  return true;
}

STEREO::Layout CDRMUtils::GetModeLayout(const RESOLUTION_INFO& res) const
{
  if (!m_connector || res.strId.empty())
    return STEREO::Layout::NONE;

  const int index = std::atoi(res.strId.c_str());
  if (index < 0 || index >= m_connector->GetModesCount())
    return STEREO::Layout::NONE;

  return STEREO::LayoutOf(m_connector->GetModeForIndex(index)->flags);
}

bool CDRMUtils::GetOutputMode(STEREO::Mode& mode) const
{
  if (m_fd < 0 || !m_crtc)
    return false;

  drmModeCrtcPtr crtc = drmModeGetCrtc(m_fd, m_crtc->GetCrtcId());
  if (!crtc)
    return false;

  const bool valid = crtc->mode_valid != 0;
  mode = StereoModeOf(crtc->mode);
  drmModeFreeCrtc(crtc);
  return valid;
}

std::vector<drmModeModeInfo> CDRMUtils::FramePackedModes() const
{
  std::vector<drmModeModeInfo> modes;
  if (!m_connector)
    return modes;
  for (int i = 0; i < m_connector->GetModesCount(); ++i)
  {
    const drmModeModeInfo* mode = m_connector->GetModeForIndex(i);
    if (STEREO::LayoutOf(mode->flags) == STEREO::Layout::FRAME_PACKING)
      modes.push_back(*mode);
  }
  return modes;
}

STEREO::Mode CDRMUtils::GetSelectedStereoMode() const
{
  return m_mode ? StereoModeOf(*m_mode) : STEREO::Mode{};
}

bool CDRMUtils::FramePackedByOffsets() const
{
  // (the mode first: no other mode asks the driver for its name)
  return m_mode && STEREO::LayoutOf(m_mode->flags) == STEREO::Layout::FRAME_PACKING &&
         DriverOf(m_fd) == "nvidia-drm";
}

bool CDRMUtils::FramePackedBufferDemands(uint32_t format, int& width) const
{
  if (!FramePackedByOffsets())
    return false;

  uint32_t bytesPerPixel = 0;
  switch (format)
  {
    case DRM_FORMAT_ARGB8888:
    case DRM_FORMAT_XRGB8888:
    case DRM_FORMAT_ARGB2101010:
    case DRM_FORMAT_XRGB2101010:
    case DRM_FORMAT_ABGR2101010:
    case DRM_FORMAT_XBGR2101010:
      bytesPerPixel = 4;
      break;
    case DRM_FORMAT_ABGR16161616F:
      bytesPerPixel = 8;
      break;
    default:
      // not a format whose pitch is known here: the width of the mode, and the buffer that
      // is made is asked (FramePackedBufferUsable())
      break;
  }

  const int needed = STEREO::FramePackedBufferWidth(StereoModeOf(*m_mode), bytesPerPixel,
                                                    STEREO::NVKMS_SURFACE_OFFSET_ALIGNMENT);
  if (needed > width)
    width = needed;
  return true;
}

bool CDRMUtils::FramePackedBufferUsable(struct gbm_bo* bo, std::string& wrong) const
{
  if (!FramePackedByOffsets())
    return true;

  if (!bo)
  {
    wrong = "there is no buffer";
    return false;
  }

  // Hades: a dumb buffer of the driver, which the buffer of GBM only stands for (drm_fb::own): what
  // its framebuffer was made of
  if (const drm_fb::Own* own = OwnFramebufferOf(bo))
  {
    if (own->modifier != DRM_FORMAT_MOD_LINEAR)
      wrong = StringUtils::Format("its framebuffer was made with the modifier {}, not "
                                  "DRM_FORMAT_MOD_LINEAR",
                                  DRMHELPERS::ModifierToString(own->modifier));
    else if (!STEREO::SecondEyeAligned(own->pitch, StereoModeOf(*m_mode),
                                       STEREO::NVKMS_SURFACE_OFFSET_ALIGNMENT))
      wrong = StringUtils::Format("with its pitch of {} bytes the second eye begins at byte {}, "
                                  "which is no multiple of {}",
                                  own->pitch, static_cast<uint64_t>(own->pitch) * m_mode->vtotal,
                                  STEREO::NVKMS_SURFACE_OFFSET_ALIGNMENT);
    else if (own->width < m_mode->hdisplay || own->height < ScanoutHeight())
      wrong = StringUtils::Format("it is {}x{}, smaller than the frame of {}x{}", own->width,
                                  own->height, m_mode->hdisplay, ScanoutHeight());
    return wrong.empty();
  }

#if defined(HAS_GBM_MODIFIERS)
  const uint64_t modifier = gbm_bo_get_modifier(bo);
  const uint32_t pitch = gbm_bo_get_stride_for_plane(bo, 0);
  // Hades (1.2.3): a block-linear buffer of NVIDIA, its right eye on the block row that
  // nvidia-drm takes it from (DRMStereo.h, BlockLinearRightEyeRow())
  const uint32_t blockRight = STEREO::BlockLinearRightEyeRow(
      StereoModeOf(*m_mode), modifier, pitch, STEREO::NVKMS_SURFACE_OFFSET_ALIGNMENT);
  if (gbm_bo_get_plane_count(bo) != 1)
    wrong = "it has more than one plane";
  else if (STEREO::IsNvidiaBlockLinear(modifier))
  {
    if (blockRight == 0)
      wrong = StringUtils::Format("with its modifier {} and pitch of {} bytes, no block row at or "
                                  "after line {} lies a multiple of {} bytes into it",
                                  DRMHELPERS::ModifierToString(modifier), pitch, m_mode->vtotal,
                                  STEREO::NVKMS_SURFACE_OFFSET_ALIGNMENT);
    else if (gbm_bo_get_width(bo) < m_mode->hdisplay ||
             gbm_bo_get_height(bo) < blockRight + m_mode->vdisplay)
      wrong = StringUtils::Format("it is {}x{}, smaller than {}x{} for the right eye from line {}",
                                  gbm_bo_get_width(bo), gbm_bo_get_height(bo), m_mode->hdisplay,
                                  blockRight + m_mode->vdisplay, blockRight);
  }
  else if (modifier != DRM_FORMAT_MOD_LINEAR)
    wrong = StringUtils::Format("its lines do not lie one after another (it was made with the "
                                "modifier {}, not DRM_FORMAT_MOD_LINEAR)",
                                DRMHELPERS::ModifierToString(modifier));
  else if (!STEREO::SecondEyeAligned(pitch, StereoModeOf(*m_mode),
                                     STEREO::NVKMS_SURFACE_OFFSET_ALIGNMENT))
    wrong = StringUtils::Format("with its pitch of {} bytes the second eye begins at byte {}, "
                                "which is no multiple of {}",
                                pitch, static_cast<uint64_t>(pitch) * m_mode->vtotal,
                                STEREO::NVKMS_SURFACE_OFFSET_ALIGNMENT);
  else if (gbm_bo_get_width(bo) < m_mode->hdisplay || gbm_bo_get_height(bo) < ScanoutHeight())
    wrong = StringUtils::Format("it is {}x{}, smaller than the frame of {}x{}",
                                gbm_bo_get_width(bo), gbm_bo_get_height(bo), m_mode->hdisplay,
                                ScanoutHeight());
#else
  wrong = "how its lines lie cannot be asked (GBM without modifiers)";
#endif
  return wrong.empty();
}

std::string CDRMUtils::DescribeFramePackedBuffer(struct gbm_bo* bo) const
{
  if (!bo || !FramePackedByOffsets())
    return {};
  // Hades: a dumb buffer of the driver (drm_fb::own), as its framebuffer was made
  if (const drm_fb::Own* own = OwnFramebufferOf(bo))
    return StringUtils::Format(
        "a dumb buffer of {}x{} ({}), pitch {} bytes, modifier {}, the second eye from line {} "
        "(byte {}), for a mode of {}x{} with {} lines in all",
        own->width, own->height,
        DRMHELPERS::FourCCToString(static_cast<const drm_fb*>(gbm_bo_get_user_data(bo))->format),
        own->pitch, DRMHELPERS::ModifierToString(own->modifier), m_mode->vtotal,
        static_cast<uint64_t>(own->pitch) * m_mode->vtotal, m_mode->hdisplay, m_mode->vdisplay,
        ScanoutHeight());
#if defined(HAS_GBM_MODIFIERS)
  const uint32_t pitch = gbm_bo_get_stride_for_plane(bo, 0);
  // Hades (1.2.3): a block-linear buffer of NVIDIA, its right eye on a block row of its own
  const uint32_t blockRight =
      STEREO::BlockLinearRightEyeRow(StereoModeOf(*m_mode), gbm_bo_get_modifier(bo), pitch,
                                     STEREO::NVKMS_SURFACE_OFFSET_ALIGNMENT);
  if (blockRight != 0)
    return StringUtils::Format(
        "a block-linear buffer of {}x{} ({}), pitch {} bytes, modifier {}, the second eye from "
        "line {} (byte {}, the first block row at or after line {}), for a mode of {}x{} with {} "
        "lines in all",
        gbm_bo_get_width(bo), gbm_bo_get_height(bo),
        DRMHELPERS::FourCCToString(gbm_bo_get_format(bo)), pitch,
        DRMHELPERS::ModifierToString(gbm_bo_get_modifier(bo)), blockRight,
        static_cast<uint64_t>(pitch) * blockRight, m_mode->vtotal, m_mode->hdisplay,
        m_mode->vdisplay, ScanoutHeight());
  return StringUtils::Format(
      "a buffer of {}x{} ({}), pitch {} bytes, modifier {}, the second eye from line {} (byte "
      "{}), for a mode of {}x{} with {} lines in all",
      gbm_bo_get_width(bo), gbm_bo_get_height(bo),
      DRMHELPERS::FourCCToString(gbm_bo_get_format(bo)), pitch,
      DRMHELPERS::ModifierToString(gbm_bo_get_modifier(bo)), m_mode->vtotal,
      static_cast<uint64_t>(pitch) * m_mode->vtotal, m_mode->hdisplay, m_mode->vdisplay,
      ScanoutHeight());
#else
  return StringUtils::Format("a buffer of {}x{}", gbm_bo_get_width(bo), gbm_bo_get_height(bo));
#endif
}

uint32_t CDRMUtils::ScanoutHeight() const
{
  return static_cast<uint32_t>(STEREO::ScanoutHeight(StereoModeOf(*m_mode)));
}

std::vector<DRMOutput> CDRMUtils::OwnOutputs(bool now, bool dolbyVision)
{
  const std::string device = m_deviceName.empty() ? DriverOf(m_fd) : m_deviceName;
  std::vector<DRMOutput> outputs;
  for (const auto& connector : m_connectors)
  {
    DRMOutput output = Describe(*connector, device, false);
    std::vector<uint8_t> edid;
    // Without a probe of the output (that would read its display, which can take its driver a
    // while): what the kernel knows of it now. A display that was connected since Kodi started is
    // known by it too; an output that the kernel does not know any more has nothing connected.
    drmModeConnectorPtr current =
        now ? drmModeGetConnectorCurrent(m_fd, *connector->GetConnectorId()) : nullptr;
    if (now && !current)
    {
      output.connected = false;
      output.usable = false;
      output.model.clear();
      output.edid.clear();
    }
    else if (current)
    {
      output.connected = current->connection == DRM_MODE_CONNECTED;
      output.usable = output.connected && current->encoder_id > 0;
      const uint32_t edidProperty = connector->GetPropertyId("EDID");
      for (int i = 0; edidProperty && output.connected && i < current->count_props; ++i)
      {
        if (current->props[i] != edidProperty || current->prop_values[i] == 0)
          continue;
        if (drmModePropertyBlobPtr blob = drmModeGetPropertyBlob(m_fd, current->prop_values[i]))
        {
          const auto* bytes = static_cast<const uint8_t*>(blob->data);
          edid.assign(bytes, bytes + blob->length);
          drmModeFreePropertyBlob(blob);
        }
      }
      drmModeFreeConnector(current);
      output.model = EdidDisplayName(edid);
      output.edid = EdidSum(edid);
    }
    else if (output.connected && dolbyVision)
      edid = connector->GetEDID();

    // (the display of an output that Kodi turned off is looked at too: a start would take it)
    if (dolbyVision && output.connected && output.type == "HDMI-A" && !output.nonDesktop &&
        !edid.empty())
    {
      const auto info = KODI::UTILS::CDisplayInfo::Create(edid, false);
      output.dolbyVision = info && info->SupportsStandardDolbyVision();
    }
    outputs.emplace_back(output);
  }
  return outputs;
}

DRMMove CDRMUtils::OutputMoveFor(const std::string& asked,
                                 bool now,
                                 std::vector<std::vector<DRMOutput>>& devices,
                                 int& here)
{
  devices.clear();
  here = -1;
  if (!m_connector)
    return {};

  // The outputs of this device, and those of the other devices as they were when this one was
  // chosen (no device is opened for this), in the order in which the devices are looked at when
  // Kodi starts.
  const std::vector<DRMOutput> own = OwnOutputs(now, true);
  int current = -1;
  for (std::size_t i = 0; i < m_connectors.size(); ++i)
  {
    if (m_connectors[i].get() == m_connector)
      current = static_cast<int>(i);
  }

  const std::size_t before =
      std::min(static_cast<std::size_t>(m_devicePosition), m_otherOutputs.size());
  const auto position = m_otherOutputs.begin() + static_cast<std::ptrdiff_t>(before);
  devices.assign(m_otherOutputs.begin(), position);
  here = static_cast<int>(devices.size());
  devices.emplace_back(own);
  devices.insert(devices.end(), position, m_otherOutputs.end());

  return MoveFor(devices, here, current, asked);
}

bool CDRMUtils::PlanOutputMove(CDRMConnector* connector, OutputMove& move, std::string& why)
{
  move = {};
  if (!connector || connector == m_connector || !m_crtc || !m_gui_plane)
  {
    why = "it is the one in use, or Kodi shows itself on none";
    return false;
  }
  if (!connector->Refresh())
  {
    why = "it cannot be read";
    return false;
  }
  if (!connector->IsConnected())
  {
    why = "nothing is connected to it now";
    return false;
  }

  // The mode its display prefers, of its modes without a 3D layout, or else the largest
  // (FindPreferredMode(), which is what a start takes where the console left none)
  int index = -1;
  for (int i = 0, area = 0; i < connector->GetModesCount(); i++)
  {
    const drmModeModeInfo* mode = connector->GetModeForIndex(i);
    if (mode->flags & DRM_MODE_FLAG_3D_MASK)
      continue;
    if (mode->type & DRM_MODE_TYPE_PREFERRED)
    {
      index = i;
      break;
    }
    if (mode->hdisplay * mode->vdisplay > area)
    {
      index = i;
      area = mode->hdisplay * mode->vdisplay;
    }
  }
  if (index < 0)
  {
    why = "its display has no mode";
    return false;
  }

  // A CRTC that can drive it: the one in use, where it can (what shows Kodi stays then), else one
  // that is off, else one whose display the commit of the move takes off it (MoveCrtc())
  uint32_t possible = 0;
  const std::vector<uint32_t> encoders = connector->GetEncoderIds();
  for (const auto& encoder : m_encoders)
  {
    if (std::ranges::find(encoders, encoder->GetEncoderId()) != encoders.end())
      possible |= encoder->GetPossibleCrtcsMask();
  }
  uint32_t active = 0;
  for (std::size_t i = 0; i < m_crtcs.size() && i < 32; ++i)
  {
    if (m_crtcs[i]->GetPropertyValue("ACTIVE").value_or(0) != 0)
      active |= uint32_t{1} << i;
  }
  const int crtcIndex = MoveCrtc(possible, static_cast<int>(m_crtc->GetOffset()),
                                 static_cast<int>(m_crtcs.size()), active);
  if (crtcIndex < 0)
  {
    why = "no CRTC of the device can drive it";
    return false;
  }

  // The plane that shows Kodi there, which takes what it shows now (its format and modifier):
  // the one in use, where that is on the same CRTC
  const RESOLUTION_INFO res = GetResolutionInfo(connector->GetModeForIndex(index));
  const PlaneType type = HasQuirk(QUIRK_NEEDSPRIMARY) ? PLANE_TYPE_PRIMARY : PLANE_TYPE_ANY;
  const uint32_t format = m_gui_plane->GetFormat();
  const uint64_t modifier = m_gui_plane->GetModifier();
  // (Hades: the CRTC, its encoder and its plane; whether there are both)
  const auto fits = [&](int at)
  {
    move.crtc = m_crtcs[at].get();
    move.encoder = nullptr;
    move.plane = nullptr;
    for (const auto& encoder : m_encoders)
    {
      if (std::ranges::find(encoders, encoder->GetEncoderId()) != encoders.end() &&
          (encoder->GetPossibleCrtcsMask() & (uint32_t{1} << at)))
      {
        move.encoder = encoder.get();
        break;
      }
    }
    if (move.crtc == m_crtc &&
        m_gui_plane->Check(res.iWidth, res.iHeight, format, modifier, m_crtc, type))
      move.plane = m_gui_plane;
    for (const auto& plane : m_planes)
    {
      if (!move.plane && plane->Check(res.iWidth, res.iHeight, format, modifier, move.crtc, type))
        move.plane = plane.get();
    }
    return move.encoder && move.plane;
  };

  // Hades: the output that Kodi leaves, where it is kept on for its sound (hades-keep-outputs, or
  // its sound in use: DecideSoundBeforeMove()), keeps its CRTC: Kodi moves to one that is off and
  // can show it there (KEEP_OUTPUTS::FreeCrtcForMove()), else to the one it always took, and the
  // output left goes off with the move
  DecideSoundBeforeMove();
  const bool leftKept = KeepsOutputOn(m_node, m_connector->GetName());
  const int freeCrtc =
      leftKept
          ? KEEP_OUTPUTS::FreeCrtcForMove(possible, active, static_cast<int>(m_crtc->GetOffset()),
                                          static_cast<int>(m_crtcs.size()))
          : -1;
  const bool onFree = freeCrtc >= 0 && fits(freeCrtc);
  if (!onFree)
    fits(crtcIndex);
  if (leftKept)
  {
    if (onFree)
      CLog::LogF(LOGINFO,
                 "{} is kept on for its sound ({}): Kodi moves to {} on CRTC {}, another than its "
                 "own, so that it can stay on",
                 m_connector->GetName(), KeptBy(m_node, {m_connector->GetName()}),
                 connector->GetName(), move.crtc->GetCrtcId());
    else
      CLog::LogF(LOGWARNING,
                 "{} is kept on for its sound ({}), but no CRTC that is off can show Kodi on {}: "
                 "it goes off with the move",
                 m_connector->GetName(), KeptBy(m_node, {m_connector->GetName()}),
                 connector->GetName());
  }
  if (!move.encoder || !move.plane)
  {
    why = !move.encoder ? "it has no encoder for that CRTC"
                        : "no plane of that CRTC takes what Kodi shows";
    return false;
  }

  move.connector = connector;
  move.modeIndex = index;
  move.mode = *connector->GetModeForIndex(index);
  move.width = res.iWidth;
  move.height = res.iHeight;
  return true;
}

void CDRMUtils::MoveOutput(const OutputMove& move)
{
  // (the next commit of a mode takes the output in use off its CRTC)
  m_moveFrom = m_connector;
  m_moveResult.reset();

  if (move.crtc != m_crtc)
    m_old_crtc = m_crtc;
  m_connector = move.connector;
  m_encoder = move.encoder;
  m_crtc = move.crtc;
  if (move.plane != m_gui_plane)
  {
    move.plane->SetFormat(m_gui_plane->GetFormat());
    move.plane->SetModifier(m_gui_plane->GetModifier());
    m_gui_plane = move.plane;
  }
  // (Kodi moves while it shows its interface only: no plane is a video's)
  m_video_plane = nullptr;
  m_mode = m_connector->GetModeForIndex(move.modeIndex);
  m_width = move.width;
  m_height = move.height;
  AllowModeset();

  CLog::LogF(LOGINFO, "Kodi shows itself on {} from the next commit, CRTC {}, in {}x{}{} @ {} Hz",
             m_connector->GetName(), m_crtc->GetCrtcId(), m_mode->hdisplay, m_mode->vdisplay,
             m_mode->flags & DRM_MODE_FLAG_INTERLACE ? "i" : "", m_mode->vrefresh);
}

DRMOutput CDRMUtils::OutputInUse()
{
  if (!m_connector)
    return {};

  // (its display is not read again for this: who asks knows it already)
  return Describe(*m_connector, m_deviceName.empty() ? DriverOf(m_fd) : m_deviceName, false);
}

DRMLook CDRMUtils::LookAtOutputs()
{
  const int numDevices = drmGetDevices2(0, nullptr, 0);
  if (numDevices <= 0)
    return {};

  std::vector<drmDevicePtr> devices(numDevices);
  const int filled = drmGetDevices2(0, devices.data(), devices.size());
  if (filled <= 0)
    return {};
  devices.resize(filled);

  DRMLook look;
  try
  {
    std::vector<SurveyedDevice> found = DevicesToLookAt(devices);
    LookAtAll(found, m_atomicAsked, true);
    look = AsLook(found);
  }
  catch (const std::exception& error)
  {
    CLog::LogF(LOGWARNING, "{}", error.what());
    look = {};
  }

  drmFreeDevices(devices.data(), devices.size());
  return look;
}

std::vector<DRMOutputOption> CDRMUtils::GetOfferedOutputs(bool now)
{
  // The connected outputs of this device, as they always were offered, and after them those of
  // the other graphics devices, as they were when this one was chosen (no device is opened for
  // this: it is asked whenever the settings are shown, also while a video plays). Where two
  // devices have a connected output of the same name, each is offered with its device. Hades:
  // each is shown by the name of its display (OfferedOutputs()); what is kept when one is chosen
  // is its name, as before. Those of this device are as they are now where now is given (a
  // display connected since Kodi started is offered too: Kodi can move to it while it runs).
  std::vector<std::vector<DRMOutput>> devices(1, OwnOutputs(now, false));
  devices.insert(devices.end(), m_otherOutputs.begin(), m_otherOutputs.end());

  return OfferedOutputs(devices);
}

std::vector<std::string> CDRMUtils::GetConnectedConnectorNames(bool now)
{
  std::vector<std::string> names;
  for (const DRMOutputOption& option : GetOfferedOutputs(now))
    names.emplace_back(option.value);
  return names;
}
