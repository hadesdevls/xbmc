/*
 *  Copyright (C) 2026 Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*
 * Hades: the questions about HDR over the HDMI port of Intel HD and UHD 6xx graphics (the kernel
 * option i915.hdmi_hdr_gmp, "HDR over HDMI on this Intel graphics": BootOption.h). A new
 * installation has it on, from its first start (fs-resize); an installation of before keeps what it
 * had, off, as nobody was asked. So, after an HDR video:
 *  - one that went out in SDR only for want of that option, to a display that says it takes HDR: the
 *    user is offered to turn it on;
 *  - the first one that went out as HDR by that option: the user is told how to go back if its
 *    colours were pale, as few displays have been tried with it.
 * Each is asked once for each display, and neither again where the user has set the option by hand.
 * This file holds what decides, with nothing of Kodi in it, so that it can be tested on the host.
 */

#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>

namespace KODI::WINDOWING::GBM::HDR_PACKET
{

enum class Ask
{
  NOTHING,
  OFFER, //!< turn it on?
  CHECK, //!< it is on, and this was the first HDR on this display: turn it off?
};

//! The video that ended, as it went out on the ordinary output (native Dolby Vision is none of this)
struct Film
{
  bool hdr = false; //!< the video itself is PQ or HLG
  bool declared = false; //!< the display declares HDR static metadata and PQ
  bool missing = false; //!< the connector has no property for the HDR metadata
  bool sent = false; //!< its HDR was signalled
  std::chrono::milliseconds lasted{0};
};

//! The option on this output
struct Option
{
  bool offered = false; //!< the connector names it, and the boot menus can be changed
  bool menus = false; //!< the boot menus start the system with it
  bool running = false; //!< the running kernel has it
};

//! A video looked into for a moment is not asked about
inline constexpr std::chrono::milliseconds LEAST{30000};
//! The answers of this many displays are kept
inline constexpr std::size_t KEPT = 16;

//! The word of an answer: "o:" and the display (offered, or the option set by hand), "c:" (checked)
inline std::string WordOf(Ask ask, std::string_view display)
{
  return std::string(ask == Ask::OFFER ? "o:" : "c:") + std::string(display);
}

inline bool Answered(std::string_view answers, Ask ask, std::string_view display)
{
  const std::string word = WordOf(ask, display);
  while (!answers.empty())
  {
    const std::size_t end = answers.find(' ');
    if (answers.substr(0, end) == word)
      return true;
    if (end == std::string_view::npos)
      break;
    answers.remove_prefix(end + 1);
  }
  return false;
}

//! The answers with this one, the oldest ones let go
inline std::string WithAnswer(std::string_view answers, Ask ask, std::string_view display)
{
  if (display.empty() || ask == Ask::NOTHING || Answered(answers, ask, display))
    return std::string(answers);
  std::string all(answers);
  if (!all.empty())
    all += ' ';
  all += WordOf(ask, display);
  std::size_t words = 1;
  for (const char c : all)
    words += c == ' ';
  for (; words > 2 * KEPT; --words)
    all.erase(0, all.find(' ') + 1);
  return all;
}

/*!
 * \brief What to ask after a video
 * \param answers what was answered before (videoscreen.hadeshdrgmpasked)
 * \param display the display, by its EDID; empty: not known, and nothing is asked
 */
inline Ask AskAfter(const Film& film,
                    const Option& option,
                    std::string_view answers,
                    std::string_view display)
{
  if (!option.offered || !film.hdr || film.lasted < LEAST || display.empty())
    return Ask::NOTHING;
  // (on in the menus and not in the kernel, or the other way round: a change waits for the next start)
  if (option.menus != option.running)
    return Ask::NOTHING;
  if (!option.running)
    return film.missing && film.declared && !film.sent &&
                   !Answered(answers, Ask::OFFER, display) && !Answered(answers, Ask::CHECK, display)
               ? Ask::OFFER
               : Ask::NOTHING;
  return film.sent && !Answered(answers, Ask::CHECK, display) ? Ask::CHECK : Ask::NOTHING;
}

} // namespace KODI::WINDOWING::GBM::HDR_PACKET
