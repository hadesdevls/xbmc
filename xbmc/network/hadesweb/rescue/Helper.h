/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/*!
 * \file
 * \brief Hades: the few things of the system that a phone asks for and that take root: each one is a fixed word that
 *        packages/mediacenter/hades-web/scripts/rescue-do of LibreELEC Hades knows, and there are no others
 *
 * Kodi asks there and so does the program that answers when Kodi does not (Rescue.cpp), which can do nothing by itself.
 */
namespace HADESWEB::HELPER
{

inline constexpr const char* SOCKET = "/run/hades-rescue/do.sock";
//! ... of a phone that came with a key (Key.h), where only SAFE, REPORT and PART are words
inline constexpr const char* KEY_SOCKET = "/run/hades-key/do.sock";

inline constexpr std::string_view RESTART_KODI = "kodi";
inline constexpr std::string_view RESTART = "restart";
inline constexpr std::string_view CLEAN = "clean"; //!< the PC again, in LibreELEC's safe mode, with the page on
inline constexpr std::string_view SAFE = "safe"; //!< Kodi again, with the safe picture
inline constexpr std::string_view LOG_WRONG = "log wrong";
inline constexpr std::string_view LOG_ALL = "log all";
inline constexpr std::string_view REPORT = "report";
inline constexpr std::string_view PART = "part "; //!< ... and its number

//! What it says, whole; nothing: it is not there, it took too long or it said too much
inline std::optional<std::string> Ask(std::string_view word, size_t most, int seconds, const char* path = SOCKET)
{
  using namespace std::chrono;
  const auto until = steady_clock::now() + std::chrono::seconds(seconds);
  const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0)
    return std::nullopt;
  std::optional<std::string> out;
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  const std::string_view to = path;
  const std::string line = std::string(word) + "\n";
  if (to.size() < sizeof(address.sun_path) && to.copy(address.sun_path, to.size()) &&
      connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 &&
      send(fd, line.data(), line.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(line.size()))
  {
    shutdown(fd, SHUT_WR);
    std::string got;
    while (true)
    {
      const auto left = duration_cast<milliseconds>(until - steady_clock::now()).count();
      pollfd one{fd, POLLIN, 0};
      if (left <= 0 || poll(&one, 1, static_cast<int>(left)) <= 0)
        break;
      char piece[16384];
      const ssize_t n = recv(fd, piece, sizeof(piece), 0);
      if (n == 0)
      {
        out = std::move(got);
        break;
      }
      if (n < 0 || got.size() + static_cast<size_t>(n) > most)
        break;
      got.append(piece, static_cast<size_t>(n));
    }
  }
  close(fd);
  return out;
}

//! ... of a word that is only done: "ok"
inline bool Do(std::string_view word, const char* path = SOCKET)
{
  const auto said = Ask(word, 64, 8, path);
  return said && *said == "ok\n";
}

} // namespace HADESWEB::HELPER
