/*
 *  Copyright (C) 2026 harment
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <istream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{
namespace KEEP_OUTPUTS
{

/*!
 * \brief The outputs that the user keeps on, with nothing on them, for their sound
 *
 * An HDMI or DisplayPort output carries sound only while it is on: its CRTC drives a mode, and
 * the audio codec of the graphics device reads the display's ELD from an output that is on. Kodi
 * turns off the outputs that it does not use (CDRMAtomic::DisableOtherOutputs(), and
 * CDRMUtils::DisableOtherDevices() for the other graphics devices), which is right for a monitor
 * and wrong for a sound bar or a receiver on a second output, which then has no sound.
 *
 * The user names those outputs in the file hades-keep-outputs of the userdata folder
 * (/storage/.kodi/userdata/hades-keep-outputs), one per line:
 *
 *   DP-1                an output of that name, on any graphics device
 *   card0-HDMI-A-2      an output of that name on one device (the names of /sys/class/drm)
 *   *                   every output (as Kodi before it turned the unused ones off)
 *   # text              a comment, whole line or after an entry
 *
 * Names are compared without regard to case. A file that is not there, or has no entry, keeps
 * nothing: Kodi turns the unused outputs off as it always did in this build.
 */
class CKeepOutputs
{
public:
  CKeepOutputs() = default;
  explicit CKeepOutputs(std::istream& in) { Parse(in); }

  //! \brief Reads the entries of a file. Earlier entries are kept.
  void Parse(std::istream& in)
  {
    std::string line;
    while (std::getline(in, line))
    {
      const auto hash = line.find('#');
      if (hash != std::string::npos)
        line.erase(hash);
      line = Trim(line);
      if (line.empty())
        continue;
      if (line == "*")
        m_all = true;
      else
        m_entries.emplace_back(Lower(line));
    }
  }

  //! \brief Whether anything is kept at all
  bool Any() const { return m_all || !m_entries.empty(); }

  //! \brief Whether the output is kept on
  //! \param node the node of its graphics device ("/dev/dri/card1")
  //! \param connector its name as Kodi names it ("DP-1", "HDMI-A-2")
  bool Keeps(const std::string& node, const std::string& connector) const
  {
    if (m_all)
      return true;
    const std::string name = Lower(connector);
    const std::string withCard = Lower(CardOfNode(node)) + "-" + name;
    return std::ranges::any_of(m_entries, [&](const std::string& entry)
                               { return entry == name || entry == withCard; });
  }

  //! \brief The entries as they will be compared, for the log
  std::string Describe() const
  {
    std::string text = m_all ? "*" : "";
    for (const std::string& entry : m_entries)
      text += (text.empty() ? "" : ", ") + entry;
    return text;
  }

  //! \brief "card1" for "/dev/dri/card1"
  static std::string CardOfNode(const std::string& node)
  {
    const auto slash = node.find_last_of('/');
    return slash == std::string::npos ? node : node.substr(slash + 1);
  }

  /*!
   * \brief Hades: the entries that name none of the outputs that were looked at, in the order of
   *        the file, for the log: a name with a typing error, or of an output that is not there
   *        ("*" names any output, and is in the list only when no output was looked at)
   * \param seen the outputs, as (node of the device, name of the output): those of the device
   *        that Kodi uses and of each other one that drives a display
   */
  std::vector<std::string> Unmatched(
      const std::vector<std::pair<std::string, std::string>>& seen) const
  {
    std::vector<std::string> unmatched;
    if (m_all && seen.empty())
      unmatched.emplace_back("*");
    for (const std::string& entry : m_entries)
    {
      const bool named = std::ranges::any_of(
          seen,
          [&entry](const auto& output)
          {
            const std::string name = Lower(output.second);
            return entry == name || entry == Lower(CardOfNode(output.first)) + "-" + name;
          });
      if (!named && std::ranges::find(unmatched, entry) == unmatched.end())
        unmatched.emplace_back(entry);
    }
    return unmatched;
  }

private:
  static std::string Trim(const std::string& text)
  {
    const auto space = [](unsigned char c) { return std::isspace(c) != 0; };
    const auto first = std::find_if_not(text.begin(), text.end(), space);
    const auto last = std::find_if_not(text.rbegin(), text.rend(), space).base();
    return first < last ? std::string(first, last) : std::string();
  }

  static std::string Lower(std::string text)
  {
    std::ranges::transform(text, text.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
  }

  bool m_all{false};
  std::vector<std::string> m_entries;
};

/*!
 * \brief Hades: how an output of the device that Kodi uses, which the user keeps on, is left by the
 *        commit that turns the other outputs off (CDRMAtomic::DisableOtherOutputs())
 *
 * Read in the drivers (Linux 7.3.1, nvidia-open 615.78.08): amdgpu refuses a CRTC that is on
 * without its primary plane (amdgpu_dm_crtc_helper_atomic_check(): "Can't enable a CRTC without
 * enabling the primary plane"), which Kodi knows as QUIRK_NEEDSPRIMARY; i915 and xe (the same
 * display code) keep a pipe on with no plane, black; nvidia-drm asks nothing of the planes of a
 * CRTC (nv_drm_crtc_atomic_check()) and gives NVKMS a layer without a surface as disabled. What a
 * driver takes is asked of it all the same, in a commit that only asks (TEST_ONLY), in the order
 * of KeepModes().
 */
enum class KeepMode
{
  DETACHED, //!< on, with its planes detached: black
  UNTOUCHED, //!< on, as it was: it shows what it showed (the console)
  OFF, //!< off, as without the file
};

//! \brief Hades: the ways to ask the driver for, in that order: black, where the driver can keep
//! a CRTC on with no plane on it (not where it needs a primary plane); then as it was; then off,
//! as without the file, so that the other outputs never stay on because one is kept
inline std::vector<KeepMode> KeepModes(bool needsPrimary)
{
  if (needsPrimary)
    return {KeepMode::UNTOUCHED, KeepMode::OFF};
  return {KeepMode::DETACHED, KeepMode::UNTOUCHED, KeepMode::OFF};
}

//! \brief Hades: the first of KeepModes() that takes() says the driver takes; none when it takes
//! none of them
template<typename Takes>
std::optional<KeepMode> FirstTaken(bool needsPrimary, Takes&& takes)
{
  for (const KeepMode mode : KeepModes(needsPrimary))
  {
    if (takes(mode))
      return mode;
  }
  return std::nullopt;
}

//! \brief Hades: the CRTC that drives an output of another graphics device: the one its atomic
//! state names (its property CRTC_ID), where the driver tells it, which is what the driver itself
//! goes by; else the one of its encoder (legacy, and 0 where a driver leaves encoder_id 0);
//! 0 when it drives none
inline uint32_t CrtcOfOutput(std::optional<uint64_t> atomicCrtc, uint32_t encoderCrtc)
{
  if (atomicCrtc)
    return static_cast<uint32_t>(*atomicCrtc);
  return encoderCrtc;
}

} // namespace KEEP_OUTPUTS
} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
