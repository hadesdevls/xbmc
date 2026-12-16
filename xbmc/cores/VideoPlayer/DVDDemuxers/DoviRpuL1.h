/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace KODI::DOVI
{

//! The level 1 metadata of a Dolby Vision RPU (ETSI GS CCM 001, the dynamic block of the CM v2.9 set): the
//! darkest, brightest and mean light of the frame, as 12-bit PQ codes
struct L1
{
  uint16_t minPq = 0;
  uint16_t maxPq = 0;
  uint16_t avgPq = 0;
};

enum class RpuResult
{
  L1_FOUND, //!< a valid RPU with a level 1 block
  NO_L1, //!< a valid RPU without one (no display management data, or none of level 1)
  INVALID, //!< not an RPU this reader takes (damaged, a CRC that does not match, a form it does not know)
};

/*!
 * \brief The level 1 block of one RPU.
 * \param rpu the RPU as an HEVC NAL unit of type 62 carries it: the two bytes of the NAL header first, emulation
 *        prevention bytes still in (they are taken out here)
 * \param size its length in bytes
 * Reads every field before the extension blocks (the mapping of the base layer is skipped by its own sizes), and
 * takes the RPU only if its CRC32 matches. Never reads past \p size.
 */
RpuResult ReadL1FromHevcNal(const uint8_t* rpu, size_t size, L1& out);

/*!
 * \brief The RPU NAL units of one HEVC access unit as a demuxer gives it, in length-prefixed form (\p lengthSize
 *        bytes, from the hvcC of MP4 and Matroska) or, with \p lengthSize 0, in Annex B form (start codes, as
 *        in MPEG-TS). Each is appended to \p nals as {offset, size} into \p data.
 */
void FindRpuNals(const uint8_t* data,
                 size_t size,
                 int lengthSize,
                 std::vector<std::pair<size_t, size_t>>& nals);

//! PQ code (12 bit) to nits, SMPTE ST 2084
double PqToNits(unsigned int pq12);

} // namespace KODI::DOVI
