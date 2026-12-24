/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

namespace KODI::DVBRIDGE::BLACK
{
/*!
 * \brief (Hades) Why the black adjustment of standard Dolby Vision output (videoscreen.hadesdvblackstep,
 * issue #37) most likely cannot act on a video, for the line of kodi.log that says so once a video
 * (CDVBridgeGLES::Prepare()). The adjustment moves the trim offset of the metadata the TV is sent, and a TV
 * that maps the picture itself applies trims only where it maps:
 *  - MASTER_NOT_ABOVE: the video's mastering display (source_max_pq of its RPU) is not brighter than the peak
 *    that the TV declares for Dolby Vision (its Dolby VSVDB): a TV maps, and applies trims to, only a video
 *    mastered brighter than its own target. That target may be higher than what the TV declares, which only
 *    makes this the surer. (A Hisense that declares 1200 cd/m2: the adjustment moved a demo mastered for 4000
 *    cd/m2 and none of the films of 1000.)
 *  - NO_L5: no level 5 block is sent: some TVs apply the trim offset only with one (fandangos' measurements on
 *    an LG C1 and a MediaTek TV).
 * Neither is measured on every TV: kodi.log says "most likely". NONE where the adjustment is off, and where
 * what decides is not known (no peak declared, no mastering display read).
 */
enum Why : unsigned int
{
  NONE = 0,
  MASTER_NOT_ABOVE = 1,
  NO_L5 = 2,
};

/*!
 * \param step the black step in use (0: off)
 * \param declaredPeakPq the peak that the TV declares, a 12-bit PQ level from its Dolby VSVDB (0: not known);
 *        not a peak set by hand for the content mapping (videoscreen.hadesdvcm40manual), which is not the TV's
 * \param sourceMaxPq source_max_pq of the video's RPU (a 12-bit PQ level; negative: not read)
 * \param l5Sent a level 5 block is among the blocks sent
 */
constexpr unsigned int WhyNotActing(int step, unsigned int declaredPeakPq, int sourceMaxPq, bool l5Sent)
{
  if (step == 0)
    return NONE;
  unsigned int why = NONE;
  if (declaredPeakPq > 0 && sourceMaxPq >= 0 && static_cast<unsigned int>(sourceMaxPq) <= declaredPeakPq)
    why |= MASTER_NOT_ABOVE;
  if (!l5Sent)
    why |= NO_L5;
  return why;
}
} // namespace KODI::DVBRIDGE::BLACK
