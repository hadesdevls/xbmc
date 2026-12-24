/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "OutputHandover.h"

#include "DRMAtomic.h"
#include "DRMConnector.h"
#include "DetectedProperty.h"
#include "LibdrmKms.h"
#include "NvidiaDualMode.h"
#include "TransportSpecs.h"
#include "windowing/gbm/HDR10PlusOutput.h"
#include "windowing/gbm/HdmiVrrOff.h"
#include "windowing/gbm/OutputFormat.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <string>

#include <xf86drm.h>
#include <xf86drmMode.h>

using namespace KODI::WINDOWING::GBM;
namespace OS = KODI::WINDOWING::GBM::OUTPUT_STATE;

namespace
{
std::atomic<int> g_converterUse{0};
// Hades: what the user found of the converter with this display, and its test running
std::atomic<int> g_converterTested{0};
std::atomic<bool> g_converterTrial{false};

// ---- what the drivers call things (TransportSpecs.h) ----

using OS::TRANSPORT::KERNEL_AVI_BT2020;
using OS::TRANSPORT::KERNEL_DV;
using OS::TRANSPORT::KERNEL_HDMI14B;
using OS::TRANSPORT::KERNEL_HDR_TUNNEL;
using OS::TRANSPORT::KERNEL_LOW_LATENCY;
using OS::TRANSPORT::KERNEL_UNREAD;
using OS::TRANSPORT::NVIDIA_HDMI14B;
using OS::TRANSPORT::NVIDIA_LOW_LATENCY;
using OS::TRANSPORT::NVIDIA_VSIF;
static_assert(OS::TRANSPORT::ROTATE_0 == DRM_MODE_ROTATE_0);

//! The signals that say the transport is on, per kind of driver
constexpr const char* KERNEL_SIGNALS[] = {KERNEL_DV, KERNEL_LOW_LATENCY, KERNEL_HDMI14B,
                                          KERNEL_HDR_TUNNEL, KERNEL_UNREAD};
constexpr const char* NVIDIA_SIGNALS[] = {NVIDIA_VSIF, NVIDIA_LOW_LATENCY, NVIDIA_HDMI14B};

//! What nvidia-drm needs on a connector for native output
constexpr const char* NVIDIA_NEEDS[] = {NVIDIA_VSIF, "max bpc", "dithering mode"};

// Dolby VSIF payload: IEEE OUI 00-D0-46 (in the order that nvidia-drm takes it) followed by the
// content bytes, with only the Dolby Vision signal bit set; the driver adds the InfoFrame header
// (type 0x81, version 1, length 27) and the checksum.
constexpr uint8_t DOLBY_VSIF[27] = {0x46, 0xD0, 0x00, 0x02};
// ... and with the low-latency bit as well, for Dolby Vision Low-Latency; nvidia-drm takes it only
// with NV_HDMI_DV_LOW_LATENCY, and NVKMS then sends the AVI InfoFrame of YCbCr 4:2:2 with it
constexpr uint8_t DOLBY_VSIF_LOW_LATENCY[27] = {0x46, 0xD0, 0x00, 0x03};

std::string& StatePath()
{
  static std::string path = "/run/hades-dv-state";
  return path;
}

//! Blobs made for the leftover of a previous session: they live until the next one is staged (the
//! commit that carries them is made after), and the kernel gives them back with the descriptor
std::vector<uint32_t>& LeftoverBlobs()
{
  static auto* blobs = new std::vector<uint32_t>();
  return *blobs;
}

//! DVBRIDGE_DV_CONVERTER and NV_DUAL_MODE_TMDS of the connector in use, as the kernel wrote them
//! when it last looked at the display (CDetectedProperty): asked with each picture
CDetectedProperty& ConverterKept()
{
  static CDetectedProperty kept;
  return kept;
}
CDetectedProperty& DualModeKept()
{
  static CDetectedProperty kept;
  return kept;
}
//! Hades: DVBRIDGE_DUAL_MODE of the connector in use, as the kernel wrote it (DVDualMode.h)
CDetectedProperty& KernelDualModeKept()
{
  static CDetectedProperty kept;
  return kept;
}
//! Hades: NV_DUAL_MODE_ADAPTOR of the connector in use, as nvidia-drm wrote it (NvidiaDualMode.h)
CDetectedProperty& NvidiaAdaptorKept()
{
  static CDetectedProperty kept;
  return kept;
}
//! NV_DUAL_MODE_TMDS of a DisplayPort connector that has it, as the kernel wrote it (nothing
//! otherwise)
std::optional<uint64_t> NvidiaDualModeTmds(CDRMConnector& connector)
{
  if (connector.GetType() != "DP" || !connector.SupportsProperty(NVIDIA_DUAL_MODE::PROPERTY))
    return std::nullopt;
  return DualModeKept().Get(connector.GetId(), [&connector]
                            { return connector.ReadPropertyValue(NVIDIA_DUAL_MODE::PROPERTY); });
}

bool AnySet(CDRMConnector& connector, const char* const* names, size_t count)
{
  for (size_t i = 0; i < count; ++i)
    if (connector.GetPropertyValue(names[i]).value_or(0) != 0)
      return true;
  return false;
}

//! The plane that \p drm sends the output through: the GUI plane or, with one plane, the video one
CDRMPlane* OutputPlane(CDRMAtomic& drm)
{
  return drm.GetGuiPlane() ? drm.GetGuiPlane() : drm.GetVideoPlane();
}

} // namespace

void COutputHandover::SetConverterUse(DV_CONVERTER::Use use)
{
  g_converterUse = static_cast<int>(use);
}

void COutputHandover::SetConverterTested(DV_CONVERTER::Tested tested)
{
  g_converterTested = static_cast<int>(tested);
}

void COutputHandover::SetConverterTrial(bool trial)
{
  g_converterTrial = trial;
}

void COutputHandover::SetStatePath(std::string path)
{
  StatePath() = std::move(path);
}

namespace
{
// A failed read is not a driver without the property. Keep that distinction for this
// decision only. CDetectedProperty caches successful reads and retries a failure later.
struct LinkStatus
{
  std::optional<uint64_t> value;
  bool unreadable{false};
};

LinkStatus ReadLink(CDRMConnector& connector, std::string_view name, CDetectedProperty& kept)
{
  if (connector.GetType() != "DP" || !connector.SupportsProperty(name))
    return {};
  const auto value = kept.Get(connector.GetId(),
                              [&connector, name] { return connector.ReadPropertyValue(name); });
  return {value, !value};
}

LinkStatus ReadConverter(CDRMConnector& connector)
{
  return ReadLink(connector, DV_CONVERTER::PROPERTY, ConverterKept());
}

DV_CONVERTER::Offer ConverterPolicy(const LinkStatus& converter)
{
  if (converter.unreadable)
    return {true, false, "converter", "could not read the display converter status"};
  if (!converter.value)
    return {};
  // (the test of a converter takes it as On while it runs)
  const auto use =
      g_converterTrial ? DV_CONVERTER::Use::ON : DV_CONVERTER::UseOf(g_converterUse);
  return DV_CONVERTER::Decide(use, true, converter.value,
                              static_cast<DV_CONVERTER::Tested>(g_converterTested.load()));
}
} // namespace

std::optional<uint64_t> COutputHandover::ConverterVerdict(CDRMConnector& connector)
{
  return ReadConverter(connector).value;
}

DV_CONVERTER::Identity COutputHandover::ConverterIdentity(CDRMConnector& connector)
{
  if (connector.GetType() != "DP" || !connector.SupportsProperty(DV_CONVERTER::ID_PROPERTY))
    return {};
  return DV_CONVERTER::IdentityOf(connector.ReadPropertyBlob(DV_CONVERTER::ID_PROPERTY));
}

DV_CONVERTER::Offer COutputHandover::ConverterOffer(CDRMConnector& connector)
{
  return ConverterPolicy(ReadConverter(connector));
}

std::optional<uint64_t> COutputHandover::DualModeVerdict(CDRMConnector& connector)
{
  return ReadLink(connector, DV_DUAL_MODE::PROPERTY, KernelDualModeKept()).value;
}

DV_DUAL_MODE::Offer COutputHandover::DualModeOffer(CDRMConnector& connector)
{
  const auto dual = ReadLink(connector, DV_DUAL_MODE::PROPERTY, KernelDualModeKept());
  if (dual.unreadable)
    return {true, false, "converter", "could not read the passive HDMI adapter status", false};
  if (!dual.value)
    return {};
  return DV_DUAL_MODE::Decide(true, dual.value);
}

std::optional<uint64_t> COutputHandover::NvidiaAdaptorVerdict(CDRMConnector& connector)
{
  return ReadLink(connector, NVIDIA_DUAL_MODE::ADAPTOR_PROPERTY, NvidiaAdaptorKept()).value;
}

std::optional<uint64_t> COutputHandover::NvidiaAdaptorRefusal(CDRMConnector& connector)
{
  const auto adaptor = NvidiaAdaptorVerdict(connector);
  if (NVIDIA_DUAL_MODE::AdaptorRefusesDV(connector.GetType(), NvidiaDualModeTmds(connector),
                                         adaptor))
    return adaptor;
  return std::nullopt;
}

namespace
{
// Use the same converter reading for the driver and the signal it may send. In
// particular, a failed read followed by a successful one cannot turn Standard into
// Low-Latency between the two checks.
COutputHandover::Driver DriverFor(CDRMConnector& connector, const LinkStatus* converter)
{
  using Driver = COutputHandover::Driver;
  if (connector.SupportsProperty(KERNEL_DV))
  {
    // An active converter or an identified passive HDMI adapter can carry Standard.
    // Older drivers without either property keep their original behavior.
    const auto offer = converter ? ConverterPolicy(*converter)
                                 : COutputHandover::ConverterOffer(connector);
    const auto dual = COutputHandover::DualModeOffer(connector);
    return DV_DUAL_MODE::KernelOffered(offer.applies, offer.offered, dual)
               ? Driver::KMS_PROPERTIES
               : Driver::NONE;
  }
  // nvidia-drm: an HDMI connector, or DisplayPort driven as HDMI through a passive adapter.
  const std::string type = connector.GetType();
  std::optional<uint64_t> dualMode;
  if (type == "DP" && connector.SupportsProperty(NVIDIA_DUAL_MODE::PROPERTY))
    dualMode = DualModeKept().Get(connector.GetId(), [&connector]
                                  { return connector.ReadPropertyValue(NVIDIA_DUAL_MODE::PROPERTY); });
  if (!NVIDIA_DUAL_MODE::DrivenAsHdmi(type, dualMode))
    return Driver::NONE;
  const auto adapter =
      ReadLink(connector, NVIDIA_DUAL_MODE::ADAPTOR_PROPERTY, NvidiaAdaptorKept());
  if (adapter.unreadable || NVIDIA_DUAL_MODE::AdaptorRefusesDV(type, dualMode, adapter.value))
    return Driver::NONE;
  const bool complete = std::ranges::all_of(NVIDIA_NEEDS, [&connector](const char* name)
                                            { return connector.SupportsProperty(name); });
  return complete ? Driver::NVIDIA_DRM : Driver::NONE;
}
} // namespace

COutputHandover::Driver COutputHandover::DriverOf(CDRMConnector& connector)
{
  return DriverFor(connector, nullptr);
}

bool COutputHandover::SupportsLowLatency(CDRMConnector& connector)
{
  // Hades: never through a display converter: the kernel refuses it there (DV_CONVERTER::Behind())
  const auto converter = ReadConverter(connector);
  if (converter.unreadable || DV_CONVERTER::Behind(converter.value))
    return false;
  switch (DriverFor(connector, &converter))
  {
    case Driver::KMS_PROPERTIES:
      return connector.SupportsProperty(KERNEL_LOW_LATENCY);
    case Driver::NVIDIA_DRM:
      return connector.SupportsProperty(NVIDIA_LOW_LATENCY);
    default:
      return false;
  }
}

bool COutputHandover::SupportsHdr10Tunnel(CDRMConnector& connector)
{
  // Hades: ... and through a display converter only where it is the LSPCON of the board
  // (DV_CONVERTER::HdrTunnelThrough())
  const auto converter = ReadConverter(connector);
  return !converter.unreadable && DriverFor(connector, &converter) == Driver::KMS_PROPERTIES &&
         connector.SupportsProperty(KERNEL_HDR_TUNNEL) &&
         DV_CONVERTER::HdrTunnelThrough(converter.value,
                                        [&connector] { return ConverterIdentity(connector); });
}

bool COutputHandover::SupportsHdmi14b(CDRMConnector& connector)
{
  // Hades: never through a display converter: the kernel refuses it there (DV_CONVERTER::Behind())
  const auto converter = ReadConverter(connector);
  if (converter.unreadable || DV_CONVERTER::Behind(converter.value))
    return false;
  switch (DriverFor(connector, &converter))
  {
    case Driver::KMS_PROPERTIES:
      return connector.SupportsProperty(KERNEL_HDMI14B);
    case Driver::NVIDIA_DRM:
      return connector.SupportsProperty(NVIDIA_HDMI14B);
    default:
      return false;
  }
}

bool COutputHandover::SupportsUnread(CDRMConnector& connector)
{
  // (never through a display converter: the kernel refuses it there)
  const auto converter = ReadConverter(connector);
  if (converter.unreadable || DV_CONVERTER::Behind(converter.value))
    return false;
  const Driver driver = DriverFor(connector, &converter);
  return driver == Driver::NVIDIA_DRM ||
         (driver == Driver::KMS_PROPERTIES && connector.SupportsProperty(KERNEL_UNREAD));
}

unsigned int COutputHandover::Hdmi14bVic(const drmModeModeInfo& mode)
{
  const bool notProgressive =
      (mode.flags & (DRM_MODE_FLAG_INTERLACE | DRM_MODE_FLAG_DBLSCAN | DRM_MODE_FLAG_3D_MASK)) != 0;
  return DV_HDMI14B::HdmiVic(mode.hdisplay, mode.vdisplay, mode.clock, mode.htotal, mode.vtotal,
                             notProgressive);
}

// ---- a transport that was left on the output ----

namespace
{
//! Stages the properties of the record of a previous session that are still as the transport made
//! them; how many
size_t StageRecord(CDRMAtomic& drm)
{
  auto& blobs = LeftoverBlobs();
  const int fd = drm.GetFileDescriptor();
  for (const uint32_t blob : blobs)
    drmModeDestroyPropertyBlob(fd, blob);
  blobs.clear();

  const auto text = OS::CSnapshot::ReadFile(StatePath());
  if (!text)
    return 0;
  const auto record = OS::CSnapshot::Parse(*text);
  if (!record)
  {
    CLog::Log(LOGWARNING,
              "DVBridge: the record of the transport that a previous session left ({}) "
              "cannot be read: the defaults of the driver are staged instead",
              StatePath());
    return 0;
  }
  CDRMObject* objects[3] = {drm.GetConnector(), drm.GetCrtc(), nullptr};
  for (CDRMPlane* plane : {drm.GetGuiPlane(), drm.GetVideoPlane()})
    if (plane && plane->GetId() == record->objects[2])
      objects[2] = plane;
  for (int i = 0; i < 3; ++i)
    if (!objects[i] || objects[i]->GetId() != record->objects[i])
    {
      CLog::Log(LOGINFO,
                "DVBridge: the record of a previous session is of another output "
                "(connector {}, CRTC {}, plane {}): not used",
                record->objects[0], record->objects[1], record->objects[2]);
      return 0;
    }

  OS::CLibdrmKms kms(fd);
  auto plan = OS::CSnapshot::PlanLeftover(*record, kms);
  blobs = plan.blobs;
  std::string names;
  size_t staged = 0;
  for (const auto& change : plan.changes)
  {
    if (!drm.AddProperty(objects[static_cast<int>(change.role)], change.name.c_str(), change.value))
      continue;
    names += (names.empty() ? "" : ", ") + change.name;
    ++staged;
  }
  std::string left;
  for (const auto& name : plan.skipped)
    left += (left.empty() ? "" : ", ") + name;
  std::string toKodi;
  for (const auto& name : plan.toKodi)
    toKodi += (toKodi.empty() ? "" : ", ") + name;
  CLog::Log(LOGINFO,
            "DVBridge: {} propert{} put back from the record of the previous session ({}){}{}{}{}",
            staged, staged == 1 ? "y" : "ies",
            names.empty() ? "none was still as the transport "
                            "made it"
                          : names,
            left.empty() ? "" : "; not touched, as they are not what the transport left: ", left,
            toKodi.empty() ? ""
                           : "; left at the value of the transport, for the first change of "
                             "mode of Kodi to set its own (they depend on the mode): ",
            toKodi);
  return staged;
}

//! The values that a driver starts with, for what the transport changes, where the record does not
//! say (it is gone, or the transport is of before it was kept)
void StageDefaults(CDRMAtomic& drm, bool kmsSignals, bool nvidiaSignals)
{
  CDRMConnector* connector = drm.GetConnector();
  const auto put = [&drm](CDRMObject* object, const char* name, std::optional<uint64_t> value)
  {
    if (object && value && !drm.RequestValue(object, name))
      drm.AddProperty(object, name, *value);
  };
  const auto off = [&](const char* name)
  {
    if (connector->SupportsProperty(name))
      put(connector, name, 0);
  };
  if (kmsSignals)
    for (const char* name : KERNEL_SIGNALS)
      off(name);
  if (nvidiaSignals)
  {
    // (together: nvidia-drm takes neither without the other)
    for (const char* name : NVIDIA_SIGNALS)
      off(name);
  }
  // The transport limited the link to 8 bpc without dither; the ordinary output sets neither.
  if (const auto limits = connector->GetRangePropertyLimits("max bpc"))
    put(connector, "max bpc", limits->second);
  put(connector, "dithering mode", connector->GetPropertyEnumValue("dithering mode", "auto"));
  // It also forced full-range RGB and opaque, unblended planes, which the ordinary output never
  // sets: the defaults of the drivers (Kodi's limited range, where the driver makes it, is asked
  // again with the next mode set: CWinSystemGbm::StageRgbRange())
  put(connector, "Broadcast RGB", connector->GetPropertyEnumValue("Broadcast RGB", "Automatic"));
  for (CDRMPlane* plane : {drm.GetGuiPlane(), drm.GetVideoPlane()})
  {
    if (!plane)
      continue;
    put(plane, "pixel blend mode",
        plane->GetPropertyEnumValue("pixel blend mode", "Pre-multiplied"));
    if (const auto limits = plane->GetRangePropertyLimits("alpha"))
      put(plane, "alpha", limits->second);
  }
}
} // namespace

void COutputHandover::RepairAfterCrash(CDRMAtomic& drm)
{
  CDRMConnector* connector = drm.GetConnector();
  if (!connector)
    return;
  // An HDR10+ InfoFrame of a previous session, whatever else is left (CHDR10PlusOutput)
  if (CHDR10PlusOutput::ClearLeftover(drm, *connector))
    CLog::Log(LOGWARNING,
              "HDR10+: {} of a previous session is still set on the connector; "
              "cleared with the first modeset",
              CHDR10PlusOutput::PROPERTY);
  // Only where a transport signal proves it: otherwise nothing is touched, and a record of a
  // transport that is gone is stale
  const bool kmsSignals = AnySet(*connector, KERNEL_SIGNALS, std::size(KERNEL_SIGNALS));
  const bool nvidiaSignals = AnySet(*connector, NVIDIA_SIGNALS, std::size(NVIDIA_SIGNALS));
  if (!kmsSignals && !nvidiaSignals)
  {
    std::remove(StatePath().c_str());
    return;
  }
  // (On nvidia-drm it may also be the vendor InfoFrame of Kodi's 3D output, which uses the same
  // property: a Kodi that ended while a 3D display was told of a layout.)
  CLog::Log(LOGWARNING,
            "DVBridge: {} of a previous session is still set on the connector; resetting it "
            "with the first modeset",
            kmsSignals ? "native Dolby Vision output"
                       : "an HDMI vendor InfoFrame (native Dolby Vision output, or 3D output)");
  StageRecord(drm);
  StageDefaults(drm, kmsSignals, nvidiaSignals);
}

// ---- the capture ----

bool COutputHandover::ResolveOutput(CDRMAtomic& drm, std::array<CDRMObject*, 3>& objects) const
{
  const auto idOf = [](const CDRMObject* object) { return object ? object->GetId() : 0u; };
  CDRMConnector* connector = drm.GetConnector();
  CDRMCrtc* crtc = drm.GetCrtc();
  CDRMPlane* gui = drm.GetGuiPlane();
  CDRMPlane* video = drm.GetVideoPlane();
  const uint32_t had[3] = {m_snapshot.ObjectOf(OS::Role::CONNECTOR),
                           m_snapshot.ObjectOf(OS::Role::CRTC),
                           m_snapshot.ObjectOf(OS::Role::PLANE)};
  const auto found = OS::SameOutput(had, idOf(connector), idOf(crtc), idOf(gui), idOf(video));
  if (!found.same)
  {
    CLog::Log(std::exchange(m_resolveSaid, true) ? LOGDEBUG : LOGWARNING,
              "DVBridge: the output is not the one that was captured any more (the {} is {}, it "
              "was {}): nothing is staged for it",
              OS::RoleName(found.differs), found.has, found.had);
    return false;
  }
  objects = {connector, crtc, found.plane == 0 ? gui : video};
  return true;
}

bool COutputHandover::TakeOver(
    CDRMAtomic& drm, uint64_t ownVsif, bool lowLatency, bool hdmi14b, bool hdr10Tunnel)
{
  m_takeOverFailure.clear();
  const auto fail = [this](std::string why)
  {
    m_takeOverFailure = std::move(why);
    return false;
  };
  if (HoldsOutput())
    return fail("an output is captured already");
  CDRMConnector* connector = drm.GetConnector();
  CDRMCrtc* crtc = drm.GetCrtc();
  CDRMPlane* plane = OutputPlane(drm);
  if (!connector || !crtc || !plane)
    return fail("no connector, CRTC or plane is in use");
  if (drm.GetGuiPlane() && drm.GetVideoPlane())
    return fail("a GUI plane and a video plane are both in use");
  const Driver driver = DriverOf(*connector);
  if (driver == Driver::NONE)
    return fail("the connector has no Dolby Vision output driver");
  // Low-Latency only where the driver has it (fail closed: no other signal instead)
  if (lowLatency && !SupportsLowLatency(*connector))
    return fail("the driver of the connector cannot send Dolby Vision Low-Latency");
  // ... and the HDMI 1.4b signalling likewise, never with Low-Latency (the drivers refuse both)
  if (hdmi14b && lowLatency)
    return fail("Low-Latency and the HDMI 1.4b signalling are asked for together");
  // HDR over the tunnel is none of the Dolby Vision signals, and only the kernel's backends have it
  if (hdr10Tunnel && (lowLatency || hdmi14b))
    return fail("HDR over the tunnel is asked for together with a Dolby Vision signal");
  if (hdr10Tunnel && !SupportsHdr10Tunnel(*connector))
    return fail("the driver of the connector cannot send HDR over the tunnel (no "
                "DVBRIDGE_HDR10_TUNNEL_LAB)");
  if (hdmi14b && !SupportsHdmi14b(*connector))
    return fail("the driver of the connector cannot send the older Dolby Vision signalling, the "
                "HDMI 1.4b vendor InfoFrame");
  if (driver == Driver::KMS_PROPERTIES && connector->GetPropertyValue(KERNEL_DV) != 0)
    return fail("DVBRIDGE_DV_STANDARD_LAB is set on the connector already");
  // Nothing else may be sending an HDMI vendor InfoFrame through the property already, but the
  // one that Kodi's 3D output leaves there to tell the display that a 3D layout ended: it says
  // nothing of the picture, and the Dolby one takes its place for good.
  const auto vsifBefore = connector->GetPropertyValue(NVIDIA_VSIF);
  const bool vsifOwn = ownVsif != 0 && vsifBefore == ownVsif;
  if (driver == Driver::NVIDIA_DRM && vsifBefore != 0 && !vsifOwn)
    return fail("another HDMI vendor InfoFrame is set on the connector (NV_HDMI_VSIF_METADATA)");

  const int fd = drm.GetFileDescriptor();
  OS::CLibdrmKms kms(fd);

  // The signal of nvidia-drm, a blob: the Dolby vendor InfoFrame, or with the HDMI 1.4b signalling
  // the one that names the HDMI_VIC of the mode selected (it is made again for the mode of a commit
  // that changes it: UseHdmi14bVsif())
  CDRMPropertyBlob vsif;
  std::array<CDRMPropertyBlob, DV_HDMI14B::HDMI_VICS> hdmi14bVsif;
  unsigned int vic = 0;
  uint32_t signal = 0;
  if (driver == Driver::NVIDIA_DRM)
  {
    if (hdmi14b)
    {
      const auto* mode = drm.GetSelectedMode();
      vic = mode ? Hdmi14bVic(*mode) : 0;
      const auto payload = DV_HDMI14B::Payload(vic);
      hdmi14bVsif[vic] = CDRMPropertyBlob(fd, payload.data(), payload.size());
      if (!hdmi14bVsif[vic].IsValid())
        return fail("the blob of the HDMI 1.4b vendor InfoFrame could not be made");
      signal = hdmi14bVsif[vic].Get();
    }
    else
    {
      const uint8_t* payload = lowLatency ? DOLBY_VSIF_LOW_LATENCY : DOLBY_VSIF;
      vsif = CDRMPropertyBlob(fd, payload, sizeof(DOLBY_VSIF));
      if (!vsif.IsValid())
        return fail("the blob of the Dolby vendor InfoFrame could not be made");
      signal = vsif.Get();
    }
  }

  // What the transport sets (TransportSpecs.h)
  OS::TRANSPORT::Kind kind;
  kind.nvidia = driver == Driver::NVIDIA_DRM;
  kind.lowLatency = lowLatency;
  kind.hdmi14b = hdmi14b;
  kind.hdr10Tunnel = hdr10Tunnel;
  kind.signal = signal;
  // Hades: BT.2020 in the AVI InfoFrame of the Standard tunnel where it is asked for
  // (SetAviBt2020()); on the kernel's backends only where the driver has the property: an older
  // kernel sends no colorimetry, as before, and the log says so
  const bool standard = !lowLatency && !hdmi14b && !hdr10Tunnel;
  kind.aviBt2020 = m_aviBt2020 && standard &&
                   (driver == Driver::NVIDIA_DRM || connector->SupportsProperty(KERNEL_AVI_BT2020));
  m_aviBt2020Taken = kind.aviBt2020;
  // Hades: a display that the kernel would refuse for its block, tried or seen by its user
  kind.unread = m_displayTried && standard && driver == Driver::KMS_PROPERTIES;
  // Hades: the content type of the AVI InfoFrame (SetContentType()), where the connector has it
  kind.contentType =
      m_contentType && connector->SupportsProperty("content type") ? m_contentType : nullptr;
  if (m_aviBt2020)
    CLog::Log(LOGINFO, "DVBridge: the AVI InfoFrame of the tunnel {}",
              kind.aviBt2020 ? (driver == Driver::NVIDIA_DRM
                                    ? "is to say BT.2020 colorimetry, as licensed set-top boxes send "
                                      "it (Colorspace BT2020_RGB)"
                                    : "is to say BT.2020 colorimetry, as licensed set-top boxes send "
                                      "it (DVBRIDGE_DV_AVI_BT2020_LAB)")
              : !standard ? "says what its signal says: BT.2020 in the AVI InfoFrame is set for "
                            "Dolby Vision Standard only"
                          : "says no colorimetry: the driver has no DVBRIDGE_DV_AVI_BT2020_LAB");
  const std::vector<OS::Spec> specs = OS::TRANSPORT::TransportSpecs(kind);
  constexpr auto CONNECTOR = OS::Role::CONNECTOR;
  constexpr auto CRTC = OS::Role::CRTC;
  constexpr auto PLANE = OS::Role::PLANE;

  std::vector<OS::ObjectInfo> objects;
  const std::pair<OS::Role, uint32_t> ids[] = {
      {CONNECTOR, connector->GetId()}, {CRTC, crtc->GetId()}, {PLANE, plane->GetId()}};
  for (const auto& [role, id] : ids)
  {
    auto info = kms.Describe(role, id);
    if (!info)
      return fail(std::string("the properties of the ") + OS::RoleName(role) +
                  " could not be read");
    objects.push_back(std::move(*info));
  }

  OS::Policy policy;
  policy.hdrMetadataIsKodis = hdr10Tunnel;
  const auto captured = m_snapshot.Capture(kms, objects, specs, policy);
  if (!captured.ok)
    return fail(captured.failure);
  // (nvidia-drm: the InfoFrame of Kodi's 3D output is not put back when native output ends: the
  // property is left empty)
  if (vsifOwn)
    m_snapshot.LeaveEmpty(kms, CONNECTOR, NVIDIA_VSIF);

  // Do not silently corrupt tunnel bytes with another plane or a hardware cursor.
  std::string clash;
  if (drmModePlaneRes* planes = drmModeGetPlaneResources(fd))
  {
    for (uint32_t i = 0; i < planes->count_planes && clash.empty(); ++i)
    {
      drmModePlane* other = drmModeGetPlane(fd, planes->planes[i]);
      if (!other)
      {
        clash = "a plane could not be read";
        break;
      }
      if (other->plane_id != plane->GetId() && other->crtc_id == crtc->GetCrtcId())
        clash = "another plane (" + std::to_string(other->plane_id) +
                ") is on the CRTC: what it shows would mix with the transport";
      drmModeFreePlane(other);
    }
    drmModeFreePlaneResources(planes);
  }
  else
    clash = "the planes could not be listed";
  if (!clash.empty())
  {
    m_snapshot.Release(kms);
    return fail(clash);
  }

  m_fd = fd;
  m_drm = &drm;
  m_driver = driver;
  m_lowLatency = lowLatency;
  m_hdr10Tunnel = hdr10Tunnel;
  m_hdmi14b = hdmi14b;
  m_vsif = std::move(vsif);
  m_hdmi14bVsif = std::move(hdmi14bVsif);
  m_hdmi14bVic = hdmi14b && driver == Driver::NVIDIA_DRM ? static_cast<int>(vic) : -1;
  // A dual-mode DisplayPort connector that nvidia-drm drives as HDMI brings its link up from
  // scratch for native output (NVIDIA_DUAL_MODE::LinkFromScratch()); an HDMI one does not
  {
    const std::string type = connector->GetType();
    std::optional<uint64_t> dualMode;
    if (type == "DP" && connector->SupportsProperty(NVIDIA_DUAL_MODE::PROPERTY))
      dualMode = connector->ReadPropertyValue(NVIDIA_DUAL_MODE::PROPERTY);
    m_linkFromScratch =
        driver == Driver::NVIDIA_DRM && NVIDIA_DUAL_MODE::LinkFromScratch(type, dualMode);
  }
  m_entryRestart = true;
  m_entryNotice = true;
  m_restoreSaid = false;
  m_resolveSaid = false;
  // What the driver said of an earlier native output is not about this one
  drm.ClearDVRefused();
  SaveRecord();

  for (const auto& entry : m_snapshot.Entries())
  {
    if (entry.transport)
      CLog::Log(LOGDEBUG, "DVBridge: {} found as {}, the transport makes it {}", entry.Label(),
                OS::ValueText(entry, entry.original), OS::ValueText(entry, entry.transportValue));
    else
      CLog::Log(LOGDEBUG, "DVBridge: {} found as {}", entry.Label(),
                OS::ValueText(entry, entry.original));
    if (entry.info.name == CHdmiVrrOff::PROPERTY && entry.transport)
      CLog::Log(LOGINFO,
                "DVBridge: HDMI VRR is left off while Dolby Vision is on ({} 1, it had {}): the "
                "display gets no EMP of HDMI VRR beside the Dolby InfoFrame; the end of native "
                "output puts it back",
                CHdmiVrrOff::PROPERTY, entry.original);
  }
  if (!connector->SupportsProperty("HDR_OUTPUT_METADATA"))
    CLog::Log(
        LOGINFO,
        "DVBridge: the connector has no HDR_OUTPUT_METADATA (an HDMI output that sends no HDR "
        "metadata, as on Intel graphics before display version 10): native output keeps and "
        "puts back the rest of the output state");
  CLog::Log(LOGINFO, "DVBridge: output state captured, connector {} crtc {} plane {}: {}",
            connector->GetId(), crtc->GetId(), plane->GetId(), m_snapshot.Summary());
  CLog::Log(LOGINFO, "DVBridge: set for the transport (found -> set): {}", m_snapshot.Notable());
  CLog::Log(LOGDEBUG,
            "DVBridge: signalling of this capture: low-latency {}, HDMI 1.4b {}, HDR tunnel {}",
            lowLatency, hdmi14b, hdr10Tunnel);
  return true;
}

void COutputHandover::SaveRecord() const
{
  if (!OS::CSnapshot::WriteFile(StatePath(), m_snapshot.Serialize()))
    CLog::Log(LOGWARNING,
              "DVBridge: the transport could not be kept in {}: if Kodi ends during native output, "
              "the next start puts the output right with the defaults of the driver only",
              StatePath());
}

bool COutputHandover::NameModeInSignal(CDRMAtomic& drm)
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
      CLog::Log(LOGERROR,
                "DVBridge: the blob of the HDMI 1.4b vendor InfoFrame of HDMI_VIC {} "
                "could not be made",
                vic);
      return false;
    }
  }
  const auto signal = DV_HDMI14B::Payload(vic);
  if (!m_snapshot.SetTransport(OS::Role::CONNECTOR, NVIDIA_VSIF, blob.Get(),
                               std::vector<uint8_t>(signal.begin(), signal.end())))
    return false;
  CLog::Log(LOGDEBUG,
            "DVBridge: the HDMI 1.4b vendor InfoFrame names HDMI_VIC {} (was {}), for the mode "
            "{}x{} ({} kHz)",
            vic, m_hdmi14bVic, mode ? mode->hdisplay : 0, mode ? mode->vdisplay : 0,
            mode ? mode->clock : 0);
  m_hdmi14bVic = static_cast<int>(vic);
  return true;
}

bool COutputHandover::PutInRequest(CDRMAtomic& drm, bool handBack)
{
  std::array<CDRMObject*, 3> objects{};
  if (!HoldsOutput() || m_drm != &drm || !ResolveOutput(drm, objects))
    return false;
  // The HDMI 1.4b vendor InfoFrame of nvidia-drm names the HDMI_VIC of the mode that this commit
  // sets: it changes in the same commit as the mode (given back, it goes with the rest)
  if (!handBack && m_hdmi14b && m_driver == Driver::NVIDIA_DRM && !NameModeInSignal(drm))
    return false;
  bool allAdded = true;
  if (!handBack)
  {
    // (with each frame of the transport: nothing is made for it, the request takes the values)
    m_snapshot.ForEachTransport(
        [&](OS::Role role, const std::string& name, uint64_t value)
        {
          allAdded = drm.AddProperty(objects[static_cast<int>(role)], name.c_str(), value) &&
                     allAdded;
        });
    return allAdded;
  }
  std::vector<OS::Change> changes;
  {
    OS::CLibdrmKms kms(m_fd);
    auto plan = m_snapshot.PlanRestore(kms);
    if (!std::exchange(m_restoreSaid, true))
    {
      const auto join = [](const std::vector<OS::Change>& list)
      {
        std::string text;
        for (const auto& change : list)
          text += (text.empty() ? "" : ", ") + change.name;
        return text.empty() ? std::string("none") : text;
      };
      const auto joinNames = [](const std::vector<std::string>& list)
      {
        std::string text;
        for (const auto& name : list)
          text += (text.empty() ? "" : ", ") + name;
        return text;
      };
      CLog::Log(
          LOGINFO,
          "DVBridge: giving the output back: {} propert{} to set ({}), {} already as "
          "found{}{}{}{}{}{}",
          plan.changes.size(), plan.changes.size() == 1 ? "y" : "ies", join(plan.changes),
          plan.inPlace.size(),
          plan.notRestorable.empty() ? ""
                                     : ", not put back (a value that its property does "
                                       "not take): ",
          joinNames(plan.notRestorable),
          plan.left.empty() ? "" : ", left as they are for now: ", joinNames(plan.left),
          plan.atTransport.empty() ? ""
                                   : ", at the transport's value (the driver did not take back "
                                     "what was found): ",
          joinNames(plan.atTransport));
    }
    changes = std::move(plan.changes);
  }
  for (const auto& change : changes)
    allAdded = drm.AddProperty(objects[static_cast<int>(change.role)], change.name.c_str(),
                               change.value) &&
               allAdded;
  return allAdded;
}

void COutputHandover::HandBackRefused(CDRMAtomic& drm)
{
  if (!HoldsOutput() || m_drm != &drm)
    return;
  OS::CLibdrmKms kms(m_fd);
  const auto refusal = m_snapshot.NoteRefusal(kms);
  m_restoreSaid = false;
  const unsigned int refusals = m_snapshot.Refusals();
  if (refusal.baseRefused)
    CLog::Log(refusals <= 3 ? LOGWARNING : LOGDEBUG,
              "DVBridge: the driver refuses what ends the transport by itself ({}): the display is "
              "refusing the output (switched off?); asked again as it is",
              std::strerror(refusal.baseError));
  for (const auto& [label, error] : refusal.dropped)
    CLog::Log(LOGWARNING,
              "DVBridge: the driver would not take the {} back ({}): it is left as it is, and the "
              "rest goes on",
              label, std::strerror(error));
  // A setting that the transport made neutral and that the driver does not take back (a colour
  // format that the mode of the commit cannot carry): the end of native output goes on without it,
  // with the transport's value, and Kodi asks for its own with its next change of mode
  for (const auto& [label, error] : refusal.atTransport)
  {
    if (error)
      CLog::Log(LOGWARNING,
                "DVBridge: the driver would not take the {} back ({}): it stays at the value of the "
                "transport, and the end of native output goes on without it; Kodi asks for its "
                "own again with its next change of mode",
                label, std::strerror(error));
    else
      CLog::Log(LOGWARNING,
                "DVBridge: {} refusals of the commit that gives the output back, while the driver "
                "takes its plan in the tests (what it refuses goes with it, as the change of mode): "
                "the {} stays at the value of the transport, and the end of native output goes on "
                "without it; Kodi asks for its own again with its next change of mode",
                refusals, label);
  }
  if (refusals == OS::CSnapshot::ESSENTIAL_ONLY_AFTER)
    CLog::Log(LOGWARNING,
              "DVBridge: {} refusals of the commit that gives the output back in a row: only what "
              "ends the transport is asked now",
              refusals);
}

bool COutputHandover::HandBackTaken(CDRMAtomic& drm)
{
  if (!HoldsOutput())
    return true;
  std::array<CDRMObject*, 3> objects{};
  ResolveOutput(drm, objects);
  OS::CLibdrmKms kms(m_fd);
  // What Kodi set in the same commit (the HDR metadata of the video that follows): by the value
  // that the commit left in the properties that Kodi keeps
  const OS::CSnapshot::Acceptable kodis = [&objects](const OS::Entry& entry)
  {
    CDRMObject* object = objects[static_cast<int>(entry.role)];
    return object ? object->GetPropertyValue(entry.info.name) : std::nullopt;
  };
  const size_t total = m_snapshot.Entries().size();
  auto bad = m_snapshot.Verify(kms, kodis);
  const auto say = [](const std::vector<OS::CSnapshot::Mismatch>& list)
  {
    std::string text;
    for (const auto& mismatch : list)
      text += (text.empty() ? "" : "; ") + mismatch.label + ": found " + mismatch.got +
              ", it was " + mismatch.want;
    return text;
  };
  if (!bad.empty())
  {
    CLog::Log(LOGWARNING,
              "DVBridge: after giving the output back, {} of {} properties are not as they were "
              "found: {}",
              bad.size(), total, say(bad));
    const auto fixes = m_snapshot.Corrections(bad);
    if (!fixes.empty())
    {
      int error = kms.Commit(fixes, true);
      if (!error)
        error = kms.Commit(fixes, false);
      if (error)
        CLog::Log(LOGWARNING, "DVBridge: setting them again was refused by the driver ({})",
                  std::strerror(error));
      else
      {
        for (const auto& change : fixes)
          if (CDRMObject* object = objects[static_cast<int>(change.role)])
            object->CachePropertyValue(change.property, change.value);
        bad = m_snapshot.Verify(kms, kodis);
        CLog::Log(LOGINFO, "DVBridge: set again: {} of {} still not as found", bad.size(),
                  fixes.size());
      }
    }
  }
  // (the settings that the driver did not take back, at the value of the transport: said apart)
  std::string atTransport;
  for (const auto& label : m_snapshot.AtTransport())
    atTransport += (atTransport.empty() ? "" : ", ") + label;
  if (!atTransport.empty())
    CLog::Log(LOGWARNING,
              "DVBridge: the output is given back with what the driver did not take back of what "
              "was found at the value of the transport: {}; Kodi asks for its own again with its "
              "next change of mode",
              atTransport);
  const bool good = bad.empty() && atTransport.empty();
  if (bad.empty())
    CLog::Log(LOGINFO, "DVBridge: the output is as it was found{}: {} properties read back",
              atTransport.empty() ? "" : ", but for those at the value of the transport", total);
  else
    CLog::Log(LOGWARNING, "DVBridge: could not be put back: {}", say(bad));
  LetGo();
  return good;
}

void COutputHandover::LetGo()
{
  if (!m_snapshot.Empty())
  {
    OS::CLibdrmKms kms(m_fd);
    m_snapshot.Release(kms);
    std::remove(StatePath().c_str());
  }
  m_fd = -1;
  m_drm = nullptr;
  m_transportOn = false;
  m_driver = Driver::NONE;
  m_lowLatency = false;
  m_hdr10Tunnel = false;
  m_hdmi14b = false;
  m_hdmi14bVic = -1;
  m_vsif.Reset();
  for (auto& blob : m_hdmi14bVsif)
    blob.Reset();
  m_refusalNoticeDue = true;
  m_hdrIntentNoticeDue = true;
  m_linkFromScratch = false;
  m_entryRestart = true;
  m_entryNotice = true;
  m_restoreSaid = false;
  m_resolveSaid = false;
}
