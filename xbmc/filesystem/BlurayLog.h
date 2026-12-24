/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string_view>

namespace KODI
{
namespace BLURAYLOG
{

/*!
 * \brief Whether a line of libbluray goes to kodi.log without debug logging (LOGINFO) or only with
 *        it (LOGDEBUG). With the mask that Kodi sets (DBG_CRIT | DBG_BLURAY | DBG_NAV) libbluray
 *        reports a few dozen lines for each disc; most of them (the registers it sets, the files it
 *        opens) are for debugging, and stay so. What says whether the Java (BD-J) menus of a disc
 *        run, and why not, goes to the log:
 *        - Kodi's own process: the lines of bdj.c, of the client of the BD-J service (bdr_*.c),
 *          and those of bluray.c that speak of BD-J;
 *        - the BD-J service ("bdj-host:0: <source>:<line>: ..."): the same files there, libbluray's
 *          native BD-J code (java_awt_*, org_videolan_*, the sandbox), and every line of Java (the
 *          Java part of libbluray, and the disc's own code through it); not libbluray's core;
 *        - BD-Live: each name and connection, from either side.
 *        The service sends at most 100 lines a second (its client drops the rest and says how
 *        many).
 */
inline bool IsInfoLine(std::string_view msg)
{
  const auto starts = [](std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; };
  const auto bdjSource = [&](std::string_view line) {
    if (starts(line, "bdj") || starts(line, "bdr_") || starts(line, "java_awt_") ||
        starts(line, "org_videolan_") || starts(line, "hades_bdj"))
      return true;
    return starts(line, "bluray.c:") && line.find("BD-J") != std::string_view::npos;
  };

  if (msg.find("BD-Live: ") != std::string_view::npos)
    return true;

  constexpr std::string_view host = "bdj-host:";
  if (!starts(msg, host))
    return bdjSource(msg);

  // the service: "bdj-host:0: " and then a line as libbluray writes it there
  const size_t sep = msg.find(": ");
  if (sep == std::string_view::npos)
    return true;
  const std::string_view line = msg.substr(sep + 2);
  const std::string_view source = line.substr(0, line.find(':'));
  // Java ("org.videolan.Libbluray", "BDJSocketImpl.java"...), never a C file
  if (source.size() < 2 || source.substr(source.size() - 2) != ".c")
    return true;
  return bdjSource(line);
}

} // namespace BLURAYLOG
} // namespace KODI
