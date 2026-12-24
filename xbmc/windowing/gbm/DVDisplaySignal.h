/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/DisplayInfo.h"

#include <string_view>
#include <tuple>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*
 * Hades: what the display information decides of native Dolby Vision output: which signal it sends
 * the display, what of the display keeps it away, and what the signal asks of the output (the RGB
 * range, 2160p above 30 Hz) and of the metadata (the display management version). One place for
 * what CWinSystemGbm asks of the display information for it, so that a host test can ask it of the
 * EDIDs of many displays. Pure: the settings come in as functions, asked only where the display
 * makes them matter (as before, so that what is read of them is read at the same moments).
 */
namespace DV_DISPLAY
{
//! How native output signals Dolby Vision to the display
enum class Signal
{
  //! the tunnel of the Standard mode (TV-led), told by the Dolby vendor InfoFrame
  STANDARD,
  //! Dolby Vision Low-Latency (player-led), where the display offers no other and it is turned
  //! on in the settings (videoscreen.hadesdvlowlatency)
  LOW_LATENCY,
  //! the tunnel of the Standard mode told by the older signalling, the HDMI 1.4b vendor InfoFrame
  //! (DVHdmi14b.h), where the display asks for it (CDisplayInfo::SupportsHdmi14bDolbyVision()) and
  //! it is turned on in the settings (videoscreen.hadesdvhdmi14b)
  HDMI14B,
};

//! Hades: what Dolby Vision Low-Latency comes to for a video, where it is offered and asked for
enum class LowLatencyWay
{
  NOT_ASKED, //!< not offered, or not asked for: the signal is as SignalOf() says
  LOW_LATENCY, //!< Low-Latency, mapped to the display's target
  //! asked also where the display takes Standard (videoscreen.hadesdvllalways), and the display's
  //! Low-Latency target cannot be used: Standard, which the display takes (issue #25: it was
  //! Low-Latency, refused with its first picture, and the base layer played as HDR10)
  STANDARD,
  //! the display offers Low-Latency only, and its target cannot be used: no native output (the
  //! reason "lltarget"), and Dolby Vision plays as on a display without it
  NO_TARGET,
};

/*!
 * \brief Hades: what Dolby Vision Low-Latency comes to for a video
 * \param takesStandard the display takes Dolby Vision Standard
 * \param offersLowLatency it offers Low-Latency (a valid Dolby Vision block that gives it)
 * \param lowLatencyOn Low-Latency is turned on (videoscreen.hadesdvlowlatency, as read for the
 *        video)
 * \param always ... also where the display takes Standard (videoscreen.hadesdvllalways)
 * \param targetUsable whether the display's Low-Latency target can be mapped to: asked only where
 *        Low-Latency is offered and asked for
 */
template<typename TargetUsable>
LowLatencyWay LowLatencyWayOf(bool takesStandard,
                              bool offersLowLatency,
                              bool lowLatencyOn,
                              bool always,
                              TargetUsable targetUsable)
{
  if (!offersLowLatency || !lowLatencyOn || (takesStandard && !always))
    return LowLatencyWay::NOT_ASKED;
  if (targetUsable())
    return LowLatencyWay::LOW_LATENCY;
  return takesStandard ? LowLatencyWay::STANDARD : LowLatencyWay::NO_TARGET;
}

//! The setting of the HDMI 1.4b signalling is offered for the display: it asks for that signalling
inline bool OffersHdmi14b(const UTILS::CDisplayInfo* info)
{
  return info && info->SupportsHdmi14bDolbyVision();
}

/*!
 * \brief How native output signals Dolby Vision to a display
 * \param info its display information (nullptr: none)
 * \param lowLatencyOn whether Dolby Vision Low-Latency is turned on, as read for the video: asked
 *        only of a display that offers Low-Latency only
 * \param hdmi14bOn whether the HDMI 1.4b signalling is turned on, as read for the video: asked
 *        only of a display that asks for it (the two kinds of display have nothing in common:
 *        Low-Latency only is a version 2 block, the HDMI 1.4b signalling a version 0 or 1 one)
 */
template<typename LowLatencyOn, typename Hdmi14bOn>
Signal SignalOf(const UTILS::CDisplayInfo* info, LowLatencyOn lowLatencyOn, Hdmi14bOn hdmi14bOn)
{
  if (info && !info->SupportsStandardDolbyVision() && info->SupportsLowLatencyDolbyVisionOnly() &&
      lowLatencyOn())
    return Signal::LOW_LATENCY;
  if (info && !info->SupportsStandardDolbyVision() && info->SupportsHdmi14bDolbyVision() &&
      hdmi14bOn())
    return Signal::HDMI14B;
  return Signal::STANDARD;
}

/*!
 * \brief What of the display keeps native output away from it, as the reason code of the player
 *        information: invalid (a Dolby Vision block that is not read: in an EDID block that is
 *        not valid, or several), legacy (Dolby Vision with the older signalling only), lloff
 *        (Low-Latency only, turned off in the settings), nodv (no Dolby Vision block in an EDID
 *        read whole: the TV input offers none), edidpart (no Dolby Vision block in an EDID that
 *        was not read whole, CDisplayInfo::EdidMissingBlocks() or BaseBlockCopy(): the block may
 *        be in the part that is missing), display (a Dolby Vision block without a mode that native
 *        output sends, or no display information); "" where the display takes the signal. What of
 *        the output stands in the way is asked after this. A display that asks for the HDMI 1.4b
 *        signalling is "legacy" as before where the setting of it is off (the signal is not
 *        HDMI14B then).
 */
inline const char* Reason(const UTILS::CDisplayInfo* info, Signal signal)
{
  if (info && info->DolbyVisionBlockInvalid())
    return "invalid";
  if (info && info->SupportsLegacyDolbyVisionOnly() && signal != Signal::HDMI14B)
    return "legacy";
  // (Low-Latency would be there, and the user has not turned it on)
  if (info && !info->SupportsStandardDolbyVision() && info->SupportsLowLatencyDolbyVisionOnly() &&
      signal != Signal::LOW_LATENCY)
    return "lloff";
  if (!info || !(info->SupportsStandardDolbyVision() || signal != Signal::STANDARD))
  {
    // Hades: no Dolby Vision block at all in what was read: the EDID was not read whole (the
    // block may be in what is missing), or the TV input offers none (a TV in its 4K120/VRR input
    // mode may leave it out)
    if (info && !info->SupportsDolbyVision())
      return info->EdidMissingBlocks() || info->BaseBlockCopy() ? "edidpart" : "nodv";
    return "display";
  }
  return "";
}

/*!
 * \brief What the display offers of Dolby Vision, for the Display row of the player information
 *        standard, invalid (unreadable block), unread (unrecognized interface), legacy
 *        (older signaling only), lowlatency (Low-Latency only), part (no block in a partial
 *        EDID), none, or "" without display information
 */
inline const char* DisplayState(const UTILS::CDisplayInfo* info)
{
  if (!info)
    return "";
  // (Hades: also where its user saw the Standard mode there: what the block says is not known)
  if (info->GetDolbyVideoBlock().ModeUnknown())
    return "unread";
  if (info->SupportsStandardDolbyVision())
    return "standard";
  if (info->DolbyVisionBlockInvalid())
    return "invalid";
  if (info->SupportsLegacyDolbyVisionOnly())
    return "legacy";
  if (info->SupportsLowLatencyDolbyVisionOnly())
    return "lowlatency";
  return info->EdidMissingBlocks() || info->BaseBlockCopy() ? "part" : "none";
}

//! The reasons (Reason()) for which the log gives the shape of the display's EDID, once for each
//! EDID: those that its Dolby Vision block, or the lack of one, decides
inline bool LogsEdidShape(std::string_view code)
{
  return code == "display" || code == "invalid" || code == "legacy" || code == "lloff" ||
         code == "nodv" || code == "edidpart";
}

//! The AVI InfoFrame of the signal says full range RGB, which needs the display to let the source
//! select the RGB range (QS): every signal but Low-Latency, whose AVI InfoFrame says YCbCr in the
//! limited range (a display that asks for the HDMI 1.4b signalling is taken only with QS in its
//! EDID, and asked here as well)
constexpr bool NeedsRangeSelection(Signal signal)
{
  return signal != Signal::LOW_LATENCY;
}

//! The display takes the signal at 2160p above 30 Hz
inline bool Takes2160p60(const UTILS::CDisplayInfo& info, Signal signal)
{
  switch (signal)
  {
    case Signal::LOW_LATENCY:
      return info.SupportsLowLatencyDolbyVision2160p60();
    case Signal::HDMI14B:
      return info.SupportsHdmi14bDolbyVision2160p60();
    default:
      return info.SupportsStandardDolbyVision2160p60();
  }
}

//! The version of Dolby Vision display management that the display reads with the signal (2 and
//! up; 0 not known): which content mapping its metadata carry
inline unsigned int DmVersion(const UTILS::CDisplayInfo& info, Signal signal)
{
  return signal == Signal::HDMI14B ? info.Hdmi14bDolbyVisionDmVersion()
                                   : info.StandardDolbyVisionDmVersion();
}

//! What native output depends on in the display information (nullptr: none): when it changes, the
//! display counts as another one (CWinSystemGbm::CheckDisplayChange()). The HDMI 1.4b signalling
//! counts only with its setting on (hdmi14bOn, as read for the video): off, nothing changes.
inline auto Capabilities(const UTILS::CDisplayInfo* info, bool hdmi14bOn)
{
  const bool hdmi14b = hdmi14bOn && info && info->SupportsHdmi14bDolbyVision();
  // (Hades: every value of the target that Low-Latency maps to, as DVLowLatencyTarget() of
  // CWinSystemGbmGLESContext reads it: its peak, a 12-bit PQ level in a version 2 block and cd/m2
  // in a version 1 one, its black, likewise, and its primaries. A display whose target is another
  // one in any of them is another display: what failed on the one before is tried again.)
  static const UTILS::DolbyVideoBlock none{};
  const UTILS::DolbyVideoBlock& dv = info ? info->GetDolbyVideoBlock() : none;
  return std::make_tuple(info != nullptr, info && info->SupportsDolbyVision(),
                         info && info->SupportsStandardDolbyVision(),
                         info ? info->StandardDolbyVisionVersion() : 0u,
                         info && info->SupportsStandardDolbyVision2160p60(),
                         info && info->SupportsRGBQuantizationSelection(),
                         // Hades: Dolby Vision Low-Latency, and the display it maps to
                         info && info->SupportsLowLatencyDolbyVisionOnly(), dv.targetMaxPq,
                         dv.targetMaxNits, dv.targetMinPq, dv.targetMinNits, dv.redX, dv.redY,
                         dv.greenX, dv.greenY, dv.blueX, dv.blueY,
                         // Hades: the HDMI 1.4b signalling
                         hdmi14b, hdmi14b && info->SupportsHdmi14bDolbyVision2160p60(),
                         hdmi14b ? info->Hdmi14bDolbyVisionDmVersion() : 0u);
}
} // namespace DV_DISPLAY

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
