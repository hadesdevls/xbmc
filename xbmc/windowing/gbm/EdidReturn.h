/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <vector>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{
namespace EDID_RETURN
{

/*!
 * \brief Hades: a display with Dolby Vision whose EDID is away for a moment as a video starts
 *        (CWinSystemGbm::DVNewVideo()).
 *
 * A TV or a receiver that switches on, wakes or changes its input may drop its hot-plug line for about a second,
 * and the kernel then has no EDID for it, or sees nothing connected. A video that starts in that moment found no
 * EDID, and played without native Dolby Vision output until the next video (CDisplayLook: the display information
 * stays as it was, so HDR10 is never lost to it). Where a display with Dolby Vision was known, the video now waits
 * for the EDID, as long as MAX_MS at most, looking at what the kernel has every POLL_MS without asking the display
 * anything: the same EDID back, and native output goes on with this video; another one, and it is taken as another
 * display, with everything checked again; none in time, and the video goes on as before. One wait per absence: once
 * a wait ran out, no video waits again until an EDID has been read. This decides only, with nothing of Kodi in it,
 * so that it can be tested by itself.
 */

//! the longest a video waits for the EDID (an AV receiver that changes its input drops its hot-plug line ~1 s)
constexpr int64_t MAX_MS = 2000;
//! how often what the kernel has is looked at meanwhile
constexpr int64_t POLL_MS = 100;

//! Whether a video that starts waits for the EDID: a display with Dolby Vision was known (with its EDID), its
//! EDID is away now (none, one that cannot be read, or nothing connected), Kodi's display does not sleep, and no
//! wait has run out since an EDID was last read
inline bool Waits(bool knownDolbyVision, bool knownEdid, bool away, bool asleep, bool spent)
{
  return knownDolbyVision && knownEdid && away && !asleep && !spent;
}

enum class Step
{
  WAIT, //!< nothing yet: looked at again after POLL_MS
  SAME, //!< the EDID known is back: native output goes on with this video
  OTHER, //!< another EDID: it is taken as another display (CheckDisplayChange())
  OUT, //!< MAX_MS ran out: the video goes on as before, without native output
};

//! What a look at the kernel's EDID, waitedMs after the wait started, gives
//! \param connected the kernel sees a display connected
//! \param now the EDID that the kernel has now (empty: none)
//! \param known the EDID of the display known before it went away
inline Step Next(int64_t waitedMs,
                 bool connected,
                 const std::vector<uint8_t>& now,
                 const std::vector<uint8_t>& known)
{
  if (connected && !now.empty())
    return now == known ? Step::SAME : Step::OTHER;
  return waitedMs >= MAX_MS ? Step::OUT : Step::WAIT;
}

} // namespace EDID_RETURN
} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
