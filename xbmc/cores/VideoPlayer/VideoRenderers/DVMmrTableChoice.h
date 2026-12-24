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

//! radeonsi with its compiler ACO, every generation of GPU that it drives
inline bool RadeonsiAco(const std::string& glRenderer)
{
  return glRenderer.find("(radeonsi, ") != std::string::npos &&
         glRenderer.find(", ACO, ") != std::string::npos;
}

//! iris, which drives Gen8 (Broadwell) and later; not crocus, which drives what came before
inline bool Iris(const std::string& glVendor, const std::string& glRenderer)
{
  if (glVendor != "Intel" || glRenderer.rfind("Mesa Intel", 0) != 0)
    return false;
  const std::string family = IntelFamily(glRenderer);
  static const char* const BEFORE_GEN8[] = {"HSW", "IVB", "BYT", "SNB", "ILK",
                                            "ELK", "CTG", "BW",  "CL"};
  for (const char* old : BEFORE_GEN8)
    if (family == old)
      return false;
  return !family.empty();
}

/*!
 * \brief Whether the compiler of this GPU's driver makes the composer's program with the table
 * lighter than the one that computes every term
 *
 * Read from the compilers themselves, on Mesa 26.3 with its drivers' shims (no GPU), for the
 * composer's chroma pass of a profile 7 stream with MMR of order 3 on its chroma:
 *  - radeonsi with ACO: 229 operations in place of 620, with the table's arithmetic in integers
 *    (IntegersHere()), for 6 more reads of a texture;
 *  - iris: from Gen9 (Skylake) on, about 400 instructions for 16 pixels at once in place of 560 to
 *    660 for 8, a third of the work; on Broadwell (Gen8) 418 in place of 571, both for 16.
 * Nothing could be read of NVIDIA's compiler (dvpasstimes measures it on the GPU), nor of other
 * drivers: there it is not chosen.
 */
inline bool LighterHere(const std::string& glVendor, const std::string& glRenderer)
{
  return RadeonsiAco(glRenderer) || Iris(glVendor, glRenderer);
}

//! Whether that table's arithmetic is the lighter one in integers (dvbridge_render_use_mmr_integers():
//! the same planes): ACO knows which products fit the GPU's multiplier of 24 bits, as fast as that of
//! floats (229 operations in place of 358); the others multiply integers in several instructions
inline bool IntegersHere(const std::string& glRenderer)
{
  return RadeonsiAco(glRenderer);
}

/*!
 * \brief Whether the rows of 4:2:2 chroma of the source transport are made by the fragment pass and
 * not by the compute one (dvbridge_render_use_fragment_rows(): the same bytes)
 *
 * What advancedsettings.xml says where it says something (video/dvcomputerows), else the fragments
 * where the same compilers make them the lighter program: 224 instructions a texel of the rows on
 * iris in place of about 360 (726 to 915 for two), with four times fewer cycles, and 210 operations
 * in place of 289 with ACO. On the integrated GPU of a Ryzen 9 7950X3D 1.15 ms in place of 1.62 at
 * 4K. On the others, the compute pass, as before.
 */
inline bool FragmentRows(bool asked,
                         bool askedCompute,
                         const std::string& glVendor,
                         const std::string& glRenderer)
{
  return asked ? !askedCompute : RadeonsiAco(glRenderer) || Iris(glVendor, glRenderer);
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
