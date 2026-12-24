/*
 *  Copyright (C) 2026 Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <functional>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace KODI::UTILS::PLAYBACK_REPORT
{

/*!
 * \brief A video as it plays, in a few lines of plain text to give to somebody else
 *
 * In English, whatever the language of the interface: it is read by who helps. It is made of a
 * fixed list of values and nothing else, none of which names the video, its address, an add-on, a
 * profile of the user or this device on its network. What does not apply is left out. It fits a QR
 * code: the oldest events go first.
 * \param get a property of the player information; empty: not known
 * \param events what happened since it began, the oldest first
 */
inline std::string Compose(const std::function<std::string(std::string_view)>& get,
                           const std::vector<std::string>& events,
                           size_t most)
{
  std::string text;
  // a line of the values that are there, after its name
  const auto line =
      [&text, &get](std::string_view name, std::initializer_list<std::string_view> keys)
  {
    std::string values;
    for (std::string_view key : keys)
    {
      // ("lost:hades.play.dropped" is said "lost 3")
      std::string word;
      if (const size_t colon = key.find(':'); colon != std::string_view::npos)
      {
        word = std::string(key.substr(0, colon)) + " ";
        key.remove_prefix(colon + 1);
      }
      if (const std::string value = get(key); !value.empty())
        values += (values.empty() ? "" : ", ") + word + value;
    }
    if (!values.empty())
      text += std::string(name) + ": " + values + "\n";
  };
  line("LibreELEC Hades", {"hades.sys.hades"});
  line("Driver", {"hades.out.driver", "hades.sys.driverversion"});
  line("Display", {"hades.out.display", "DV:hades.tv.dv"});
  line("Video", {"hades.sum.vbadge", "hades.video.size", "fps", "codec", "hades.video.decoding"});
  line("Sent", {"hades.out.signal", "hades.out.mode", "hades.out.depth", "hades.out.linkformat",
                "hades.out.link", "3D:hades.out.stereo3d"});
  line("Output", {"hades.out.said"});
  line("Dolby Vision", {"hades.dv.state", "hades.dv.reason", "hades.dv.layers", "hades.dv.signal",
                        "hades.dv.path", "step:hades.dv.step", "GPU ms:hades.dv.gpu"});
  line("Sound", {"hades.sum.abadge", "hades.audio.path", "hades.audio.format",
                 "hades.audio.channels", "hades.audio.rate", "hades.audio.why"});
  line("Verdict", {"hades.sum.state", "hades.sum.code", "hades.sum.arg"});
  line("Source", {"origin", "hades.conn.code", "arriving:hades.conn.arriving", "average:average",
                  "ahead:hades.conn.ahead"});
  line("Since it began", {"played:played", "lost:lost", "out of data:outofdata"});
  // the events, as many of the last ones as fit
  std::string last;
  for (auto event = events.rbegin(); event != events.rend(); ++event)
  {
    const std::string one = "- " + *event + "\n";
    if (text.size() + last.size() + one.size() > most)
      break;
    last.insert(0, one);
  }
  text += last;
  while (text.size() > most) // (a line whole)
  {
    const size_t end = text.rfind('\n', text.size() - 2);
    text.erase(end == std::string::npos ? 0 : end + 1);
  }
  return text;
}

} // namespace KODI::UTILS::PLAYBACK_REPORT
