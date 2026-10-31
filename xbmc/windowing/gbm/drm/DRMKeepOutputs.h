/*
 *  Copyright (C) 2026 harment
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cctype>
#include <istream>
#include <string>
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

} // namespace KEEP_OUTPUTS
} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
