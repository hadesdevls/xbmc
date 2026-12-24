/*
 *  Copyright (C) 2026 Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*
 * Hades: the kernel options of the boot menus that Kodi offers as settings of the display. Two
 * parameters of drivers that are built into the kernel change what an HDMI output offers, and reach
 * those drivers only from the kernel line: i915.hdmi_hdr_gmp (HDR over the HDMI port of Intel
 * graphics of display version 9) and amdgpu.dvbridge_dce (the Dolby Vision tunnel on the display
 * cores of AMD Polaris and Vega); and i915.pcon_hd_audio (the sound of a display behind a
 * DisplayPort to HDMI converter whose display data declare stereo only, a setting of the sound).
 * The kernel names the one that changes a connector in the
 * immutable property HADES_BOOT_OPTION, whatever its value is now, and the setting is shown where
 * the connector of the output has it. Its value is the one of the boot menus, which keep it
 * ("internal-disks option NAME [on|off]" reads and writes it there): it applies from the next
 * start. What the running kernel has is in /sys/module.
 * Where nobody chose, the menus say "default", and the kernel does what it does with that display
 * core by itself: the tunnel is on by itself on Polaris, where people have seen it work, and off on
 * Vega M, Vega and Radeon VII. The kernel says which in the immutable property
 * HADES_BOOT_OPTION_DEFAULT of the same connector (linux-9905), so nothing here knows a card by its
 * name: the setting then shows that, and has it for its own default. What a person chooses is
 * written as such ("on", "off"), also where it is what the card does by itself.
 * This file holds what decides, with nothing of Kodi in it, so that it can be tested on the host.
 */

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace KODI::WINDOWING::GBM::BOOT_OPTION
{

//! The property of the connector, and the program that reads and writes the boot menus
inline constexpr const char* PROPERTY = "HADES_BOOT_OPTION";
//! ... and what the kernel does with the option there where nobody chose, "off" or "on"
inline constexpr const char* DEFAULT_PROPERTY = "HADES_BOOT_OPTION_DEFAULT";
inline constexpr const char* PROGRAM = "/usr/lib/libreelec/internal-disks";

struct Option
{
  const char* kernel; //!< the parameter as it is written on the kernel line
  const char* setting; //!< the setting of Kodi
  const char* module; //!< /sys/module/<module>/parameters/<parameter>
  const char* parameter;
  uint32_t label; //!< core strings: label, then help
  bool fresh = false; //!< a new installation has it on from its first start (fs-resize)
};

inline constexpr std::array<Option, 3> OPTIONS{{
    {"i915.hdmi_hdr_gmp", "videoscreen.hadeshdrgmp", "i915", "hdmi_hdr_gmp", 61090, true},
    {"amdgpu.dvbridge_dce", "videoscreen.hadesdvdce", "amdgpu", "dvbridge_dce", 61092},
    // (named on a DisplayPort connector only where a DisplayPort to HDMI converter is behind it,
    // linux-9892; xe names xe.pcon_hd_audio, which has no setting: xe is not built into the kernel)
    {"i915.pcon_hd_audio", "audiooutput.hadespconaudio", "i915", "pcon_hd_audio", 62160},
}};

//! The option of a name of the property (or of a setting), none for any other
inline const Option* OfKernel(std::string_view name)
{
  for (const auto& option : OPTIONS)
    if (name == option.kernel)
      return &option;
  return nullptr;
}

inline const Option* OfSetting(std::string_view id)
{
  for (const auto& option : OPTIONS)
    if (id == option.setting)
      return &option;
  return nullptr;
}

/*!
 * \brief Whether a connector that names an option offers it: on an HDMI connector, as named; on a
 *        DisplayPort one (amdgpu names amdgpu.dvbridge_dce there too, linux-9860) only while a
 *        passive dual-mode adaptor that says HDMI is behind it (DVBRIDGE_DUAL_MODE 1): the tunnel
 *        goes through such an adaptor and nowhere else on that connector, so a DisplayPort display or
 *        a converter is not offered a setting that does nothing there. Any other option named on a
 *        DisplayPort connector, or a value not known: not offered (fail closed).
 * \param dualMode DVBRIDGE_DUAL_MODE of the connector, nothing where it has no such property
 */
inline bool OfferedOn(const Option& option, bool displayPort, std::optional<uint64_t> dualMode)
{
  if (!displayPort)
    return true;
  return std::string_view(option.kernel) == "amdgpu.dvbridge_dce" && dualMode.has_value() &&
         *dualMode == 1;
}

//! What the boot menus say of an option: the answer of "internal-disks option NAME"
enum class State
{
  ON,
  OFF,
  DEFAULT, //!< nobody chose: as the card has it by itself (ByItself())
  MIXED, //!< on in some of the entries that start the system and not in others (a menu changed by hand)
  OTHER, //!< a line with the word twice, or with a value that the option does not have
  UNAVAILABLE, //!< no boot menu, or one that this system does not make (exit status 10, 11)
  FAILED, //!< the program could not be run, or said something else
};

inline const char* NameOf(State state)
{
  switch (state)
  {
    case State::ON:
      return "on";
    case State::OFF:
      return "off";
    case State::DEFAULT:
      return "default";
    case State::MIXED:
      return "mixed";
    case State::OTHER:
      return "other";
    case State::UNAVAILABLE:
      return "unavailable";
    default:
      return "failed";
  }
}

//! The state, from the exit status of the program (-1: it could not be run) and what it wrote: its
//! first line, as a word
inline State StateOf(int exitStatus, std::string_view output)
{
  const std::string_view line = output.substr(0, output.find('\n'));
  if (exitStatus == 10 || exitStatus == 11)
    return State::UNAVAILABLE;
  if (exitStatus != 0)
    return State::FAILED;
  if (line == "on")
    return State::ON;
  if (line == "off")
    return State::OFF;
  if (line == "default")
    return State::DEFAULT;
  if (line == "mixed")
    return State::MIXED;
  if (line == "other")
    return State::OTHER;
  return State::FAILED;
}

//! What the card does by itself, from the name of the value of DEFAULT_PROPERTY; off where the
//! connector has no such property (the options of Intel, which are off by themselves)
inline bool ByItself(std::string_view value)
{
  return value == "on";
}

//! What the setting shows for a state: on only where every entry starts the system with it, or
//! where nobody chose and the card has it on by itself
inline bool ShownOn(State state, bool byItself)
{
  return state == State::ON || (state == State::DEFAULT && byItself);
}

//! The setting is offered where the connector names the option, and the menus can be told and
//! changed
inline bool Offered(const Option* named, State state)
{
  return named && state != State::UNAVAILABLE && state != State::FAILED;
}

//! The arguments of the program: ask (no value), or set
inline std::vector<std::string> Arguments(const Option& option)
{
  return {PROGRAM, "option", option.kernel};
}

inline std::vector<std::string> Arguments(const Option& option, bool on)
{
  return {PROGRAM, "option", option.kernel, on ? "on" : "off"};
}

//! The outcome of a change, from the exit status of the program (internal-disks: 0 done; 14 the
//! boot partition is busy or not read-only, nothing written; 20 not changed, the menus as they
//! were; 21 and 22 not certain)
enum class Outcome
{
  DONE,
  BUSY,
  AS_IT_WAS,
  NOT_CERTAIN,
};

inline Outcome OutcomeOf(int exitStatus)
{
  switch (exitStatus)
  {
    case 0:
      return Outcome::DONE;
    case 14:
      return Outcome::BUSY;
    case 21:
    case 22:
      return Outcome::NOT_CERTAIN;
    default:
      return Outcome::AS_IT_WAS;
  }
}

//! The core string of the message of an outcome (61094 to 61097)
inline uint32_t MessageOf(Outcome outcome)
{
  switch (outcome)
  {
    case Outcome::DONE:
      return 61094;
    case Outcome::BUSY:
      return 61097;
    case Outcome::NOT_CERTAIN:
      return 61096;
    default:
      return 61095;
  }
}

//! What the running kernel has: the text of /sys/module/<module>/parameters/<parameter> ("Y", "N"),
//! as a word
inline const char* RunningOf(std::string_view text)
{
  const std::string_view word = text.substr(0, text.find('\n'));
  if (word == "Y" || word == "1")
    return "on";
  if (word == "N" || word == "0")
    return "off";
  return "unknown";
}

} // namespace KODI::WINDOWING::GBM::BOOT_OPTION
