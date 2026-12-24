/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>

namespace KODI::DVBRIDGE::MMR_TABLE
{

//! Why the composer maps the chroma by MMR with a table for each of its samples, or does not
//! (dvbridge_render_use_mmr_table(): the same composed planes, bit for bit, either way)
enum class Why
{
  //! advancedsettings.xml turns it on (video/dvmmrtable true)
  ASKED_ON,
  //! advancedsettings.xml turns it off (video/dvmmrtable false)
  ASKED_OFF,
  //! not asked, and the compiler of this GPU's driver makes the table's program the lighter one
  LIGHTER_HERE,
  //! not asked, and nothing was measured for this GPU: every term computed, as before
  NOT_MEASURED,
};

//! The family of an Intel GPU as Mesa names it in GL_RENDERER: the first word inside the parentheses
//! that end it ("Mesa Intel(R) HD Graphics 620 (KBL GT2)": "KBL"), or "" where it does not end so
inline std::string IntelFamily(const std::string& glRenderer)
{
  if (glRenderer.empty() || glRenderer.back() != ')')
    return "";
  const size_t open = glRenderer.rfind('(');
  if (open == std::string::npos)
    return "";
  const size_t end = glRenderer.find_first_of(" )", open + 1);
  return end == std::string::npos ? "" : glRenderer.substr(open + 1, end - open - 1);
}

/*!
 * \brief Whether the compiler of this GPU's driver makes the composer's program with the table
 * lighter than the one that computes every term
 *
 * Read from the compilers themselves, on Mesa 26.3 with its drivers' shims (no GPU), for the
 * composer's chroma pass of a profile 7 stream with MMR of order 3 on its chroma:
 *  - radeonsi with ACO, every generation read (GCN 3 to RDNA 4): about a fifth fewer
 *    instructions, fewer vector registers (96 to 72 on RDNA 2, 128 to 84 on GCN), and so more waves
 *    at once on each SIMD (5 to 7 on RDNA 1 and 2 and Phoenix, 8 to 9 on RDNA 3 and 4, 2 to 3 on
 *    GCN), for 6 more reads of a texture out of 24;
 *  - iris from Gen9 (Skylake, Kaby Lake, Gemini Lake) to Xe-HPG (DG2, Meteor Lake): about a fifth
 *    fewer instructions, and the program then also fits 16 pixels at once (SIMD16), which without the
 *    table only took 8;
 *  - not Broadwell (Gen8), where both fit 16 pixels at once and the estimated cycles were the same,
 *    nor the generations of crocus (Haswell and before), of which nothing was read.
 * Nothing could be read of NVIDIA's compiler (dvpasstimes measures it on the GPU), nor of other
 * drivers: there it is not chosen.
 */
inline bool LighterHere(const std::string& glVendor, const std::string& glRenderer)
{
  if (glRenderer.find("(radeonsi, ") != std::string::npos &&
      glRenderer.find(", ACO, ") != std::string::npos)
    return true;
  if (glVendor != "Intel" || glRenderer.rfind("Mesa Intel", 0) != 0)
    return false;
  const std::string family = IntelFamily(glRenderer);
  static const char* const BEFORE_GEN9[] = {"BDW", "CHV", "BSW", "HSW", "IVB", "BYT",
                                            "SNB", "ILK", "ELK", "CTG", "BW",  "CL"};
  for (const char* old : BEFORE_GEN9)
    if (family == old)
      return false;
  return !family.empty();
}

//! The choice: what advancedsettings.xml says where it says something (asked), else the table
//! where its program is the lighter one on this GPU (LighterHere())
inline Why Choose(bool asked, bool askedOn, const std::string& glVendor, const std::string& glRenderer)
{
  if (asked)
    return askedOn ? Why::ASKED_ON : Why::ASKED_OFF;
  return LighterHere(glVendor, glRenderer) ? Why::LIGHTER_HERE : Why::NOT_MEASURED;
}

inline bool Used(Why why)
{
  return why == Why::ASKED_ON || why == Why::LIGHTER_HERE;
}

} // namespace KODI::DVBRIDGE::MMR_TABLE
