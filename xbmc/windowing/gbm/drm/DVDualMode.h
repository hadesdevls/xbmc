/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace KODI::WINDOWING::GBM
{

/*!
 * \brief Hades: Dolby Vision through a passive DisplayPort dual-mode (DP++) adaptor on a DisplayPort
 *        connector of the kernel's tunnel (amdgpu)
 *
 * A passive adaptor makes the DisplayPort output of the graphics card send HDMI itself: for the
 * display it is HDMI from the card, InfoFrames included, within the TMDS clock of the adaptor. The
 * driver keeps calling the connector DisplayPort. amdgpu gives such a connector (one of a single
 * stream) the tunnel property (DVBRIDGE_DV_STANDARD_LAB) and DVBRIDGE_DUAL_MODE, read only, which
 * it writes when it looks at the display: none (a DisplayPort display, an active converter, or
 * nothing), "HDMI adaptor" (an adaptor that identifies itself as an HDMI one, with an HDMI
 * display: the tunnel goes through it), or "other adaptor" (a DVI adaptor, or one without the HDMI
 * signature: nothing says that HDMI reaches the display, and the kernel refuses the tunnel there).
 * The kernel refuses the tunnel on such a connector unless the value is "HDMI adaptor"; Kodi offers
 * it only then, so that a DisplayPort display or a converter is told why, as before, and nothing is
 * tried there.
 *
 * Nothing of DRM is here: a test runs it on the host.
 */
namespace DV_DUAL_MODE
{

constexpr std::string_view PROPERTY = "DVBRIDGE_DUAL_MODE";

//! DVBRIDGE_DUAL_MODE (enum amdgpu_dvbridge_dual_mode of the kernel)
enum class Adaptor : uint64_t
{
  NONE = 0,
  HDMI = 1,
  OTHER = 2,
};

//! What Kodi decides of a connector
struct Offer
{
  //! a DisplayPort connector that has the property
  bool applies = false;
  //! the tunnel is offered through it (where it applies)
  bool offered = false;
  //! the reason code of the Dolby Vision page of the player information when it is not
  const char* code = "";
  //! ... and in a sentence, for the log
  const char* reason = "";
  //! an adaptor is there that does not say that it is an HDMI one ("other adaptor")
  bool other = false;
};

/*!
 * \param displayPort the connector is a DisplayPort one
 * \param value DVBRIDGE_DUAL_MODE as the kernel wrote it, nothing where the connector has no such
 *        property (a kernel without it, or another driver: what was decided before stands)
 */
inline Offer Decide(bool displayPort, const std::optional<uint64_t>& value)
{
  Offer offer;
  if (!displayPort || !value)
    return offer;
  offer.applies = true;
  // (a value this Kodi does not know is taken as none: fail closed)
  const auto adaptor = static_cast<Adaptor>(*value > 2 ? 0 : *value);
  offer.other = adaptor == Adaptor::OTHER;
  if (adaptor == Adaptor::HDMI)
  {
    offer.offered = true;
    return offer;
  }
  // (the code of the player information stays "converter": its text says that the display is on a
  // DisplayPort output or converter, which this is)
  offer.code = "converter";
  offer.reason =
      adaptor == Adaptor::OTHER
          ? "the display is on a connector that the driver calls DisplayPort, behind a passive "
            "dual-mode adaptor that does not identify itself as an HDMI one, or to a display that "
            "takes DVI only; Dolby Vision goes only through a passive adaptor that says it is "
            "an HDMI one"
          : "the display is on a connector that the driver calls DisplayPort, and no passive "
            "dual-mode (DP++) adaptor is behind it (a DisplayPort display, or a DisplayPort or "
            "USB-C to HDMI converter); native output needs an HDMI connector or such an adaptor";
  return offer;
}

/*!
 * \brief Whether a connector that has the kernel's tunnel property (DVBRIDGE_DV_STANDARD_LAB) is an
 *        output of the kernel's tunnel: where the policy of a converter applies (DVConverter.h:
 *        i915 and xe, and amdgpu since linux-9831), what it offers; where this one applies
 *        (amdgpu), what it offers. A DisplayPort connector of amdgpu has both, and either way in
 *        is taken: a passive adaptor that says it is an HDMI one, or a converter that the policy
 *        offers (the kernel finds a converter only where the display is a DisplayPort sink to the
 *        port, and an adaptor only where it is an HDMI one: never both). Otherwise always, as
 *        before either existed (an HDMI connector, or a kernel without them).
 */
inline bool KernelOffered(bool converterApplies, bool converterOffered, const Offer& dual)
{
  if (converterApplies && converterOffered)
    return true;
  if (dual.applies && dual.offered)
    return true;
  return !converterApplies && !dual.applies;
}

//! Why not, for the player information and the log
struct Why
{
  const char* code = "";
  const char* reason = "";
};

/*!
 * \brief Why a DisplayPort connector of the kernel's tunnel is not an output of it (where
 *        KernelOffered() says no): the converter's reason where a converter is behind the port, or
 *        where no adaptor policy applies (i915 and xe); the adaptor's where no converter is behind
 *        it (amdgpu), and, where amdgpu looked for a converter too and found no adaptor, a reason
 *        that names both; nothing where neither policy applies
 * \param converterFound DVBRIDGE_DV_CONVERTER is there and is not none
 */
inline Why WhyNotOffered(bool converterApplies,
                         const char* converterCode,
                         const char* converterReason,
                         bool converterFound,
                         const Offer& dual)
{
  if (converterApplies && (converterFound || !dual.applies))
    return {converterCode, converterReason};
  if (!dual.applies)
    return {};
  if (converterApplies && !dual.other)
    return {"converter",
            "the display is on a connector that the driver calls DisplayPort, and neither a "
            "passive dual-mode (DP++) adaptor that says it is an HDMI one nor a DisplayPort to "
            "HDMI converter that the driver takes is behind it (a DisplayPort display, an adapter "
            "to another kind of socket, a converter behind an MST hub or on a UHBR link, or "
            "nothing); native output needs an HDMI connector, or such an adaptor or converter"};
  return {dual.code, dual.reason};
}

/*!
 * \brief Why a display that takes 3D gets no 3D mode on a DisplayPort connector: what is behind it,
 *        as the driver says (amdgpu: DVBRIDGE_DUAL_MODE, on every DisplayPort connector since
 *        linux-9860; nvidia-drm: NV_DUAL_MODE_TMDS). The drivers list HDMI 3D modes on such a
 *        connector only where a passive dual-mode (DP++) adaptor carries HDMI to the display
 *        (amdgpu_dm_stereo_layout()). Nothing where such an adaptor is there, or nothing is known:
 *        the reason of before stands ("no 3D mode for it at this refresh rate").
 * \param amdgpu DVBRIDGE_DUAL_MODE, nothing where the connector has no such property
 * \param nvidiaTmds NV_DUAL_MODE_TMDS, nothing where the connector has no such property
 */
inline const char* WhyNoStereo(const std::optional<uint64_t>& amdgpu,
                               const std::optional<uint64_t>& nvidiaTmds)
{
  if (amdgpu)
  {
    if (*amdgpu == static_cast<uint64_t>(Adaptor::HDMI))
      return nullptr;
    if (*amdgpu == static_cast<uint64_t>(Adaptor::OTHER))
      return "the display takes 3D, but the passive dual-mode adaptor on this DisplayPort output "
             "does not identify itself as an HDMI one (or the display takes DVI only): the "
             "graphics card sends HDMI 3D only through an adaptor that says HDMI";
    // (none, or a value this Kodi does not know)
    return "the display takes 3D, but no passive dual-mode (DP++) adaptor is behind this "
           "DisplayPort output: an active DisplayPort or USB-C to HDMI converter, or a DisplayPort "
           "display, gets no HDMI 3D from this graphics card; a passive DP++ adaptor that says "
           "HDMI, or an HDMI port, carries it";
  }
  if (nvidiaTmds)
    return *nvidiaTmds == 1
               ? nullptr
               : "the display takes 3D, but this DisplayPort output of the NVIDIA card drives it "
                 "as DisplayPort (an active converter, or a DisplayPort display): HDMI 3D goes "
                 "out only where the card drives it as HDMI, a dual-mode port with a passive "
                 "adaptor";
  return nullptr;
}

//! What kodi.log says of the way in, for the status of native output
inline std::string_view Way(const std::optional<uint64_t>& value)
{
  if (value && *value == static_cast<uint64_t>(Adaptor::HDMI))
    return ", on a DisplayPort connector through a passive dual-mode adaptor that identifies "
           "itself as an HDMI one (DVBRIDGE_DUAL_MODE is \"HDMI adaptor\")";
  return {};
}

} // namespace DV_DUAL_MODE
} // namespace KODI::WINDOWING::GBM
