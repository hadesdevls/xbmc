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
 *        output of the kernel's tunnel: where the policy of the converter of a board applies
 *        (DVConverter.h, i915 and xe), what it says; where this one applies (amdgpu), what it says;
 *        otherwise always, as before either existed (an HDMI connector, or a kernel without them)
 */
inline bool KernelOffered(bool converterApplies, bool converterOffered, const Offer& dual)
{
  if (converterApplies)
    return converterOffered;
  return !dual.applies || dual.offered;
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
