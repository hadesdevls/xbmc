/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "MeterLink.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iterator>
#include <thread>
#include <utility>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace KODI::WINDOWING::GBM::MEASURE
{
namespace
{

constexpr size_t MOST_LINE = 400;
constexpr size_t MOST_TYPES = 40;

//! Up to the next space, which goes too
std::string_view Word(std::string_view& of)
{
  const size_t end = std::min(of.find(' '), of.size());
  const std::string_view word = of.substr(0, end);
  of.remove_prefix(std::min(end + 1, of.size()));
  return word;
}

//! What is after "KEY=", if the next word is that
bool Value(std::string_view& of, std::string_view key, std::string_view& value)
{
  std::string_view word = Word(of);
  if (word.size() <= key.size() || word.substr(0, key.size()) != key || word[key.size()] != '=')
    return false;
  value = word.substr(key.size() + 1);
  return true;
}

bool IsWord(std::string_view word)
{
  const auto good = [](char c)
  { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; };
  return !word.empty() && word.size() <= 24 && std::ranges::all_of(word, good);
}

template<typename NUMBER>
bool Number(std::string_view word, NUMBER least, NUMBER most, NUMBER& out)
{
  NUMBER value{};
  const auto [end, wrong] = std::from_chars(word.data(), word.data() + word.size(), value);
  if (word.empty() || wrong != std::errc{} || end != word.data() + word.size() ||
      !(value >= least && value <= most))
    return false;
  out = value;
  return true;
}

//! The kinds that are taken for one that a meter does not have, the nearest first
std::string_view Alike(std::string_view kind)
{
  static constexpr std::array<std::pair<std::string_view, std::string_view>, 11> like{{
      {"qd-oled", "oled lcd-wide"},
      {"oled", "lcd-wide lcd"},
      {"lcd-qd", "lcd-wide lcd-bright lcd"},
      {"lcd-gb", "lcd-wide lcd"},
      {"lcd-wide", "lcd-gb lcd-bright lcd"},
      {"mini-led", "lcd-wide lcd-bright lcd"},
      {"lcd-bright", "lcd-wide lcd"},
      {"lcd-ccfl", "lcd"},
      {"laser", "lcd-wide lcd"},
      {"laser-phosphor", "lamp lcd-wide lcd"},
      {"lamp", "lcd"},
  }};
  const auto found =
      std::ranges::find(like, kind, &std::pair<std::string_view, std::string_view>::first);
  return found == like.end() ? std::string_view{} : found->second;
}

} // namespace

CMeterLink::CMeterLink(std::string socket, double seconds)
  : m_socket(std::move(socket)), m_seconds(seconds)
{
}

CMeterLink::~CMeterLink()
{
  Close();
}

void CMeterLink::Close()
{
  if (m_fd >= 0)
    close(m_fd);
  m_fd = -1;
  m_heard.clear();
}

std::string CMeterLink::Nonsense()
{
  Close();
  return "nonsense";
}

std::string CMeterLink::Say(std::string_view line, std::string_view data)
{
  if (m_fd < 0)
    return "gone";
  std::string all(line);
  all.append("\n").append(data);
  const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(m_seconds);
  for (size_t sent = 0; sent < all.size();)
  {
    if (m_cancelled)
    {
      // (half of a line may be sent)
      Close();
      return "stopped";
    }
    const ssize_t now =
        send(m_fd, all.data() + sent, all.size() - sent, MSG_NOSIGNAL | MSG_DONTWAIT);
    if (now > 0)
      sent += static_cast<size_t>(now);
    else if (now < 0 && errno != EAGAIN && errno != EINTR)
    {
      Close();
      return "gone";
    }
    else
    {
      pollfd wait{m_fd, POLLOUT, 0};
      poll(&wait, 1, 100);
      if (std::chrono::steady_clock::now() > until)
      {
        Close();
        return "silent";
      }
    }
  }
  return {};
}

std::string CMeterLink::Hear(std::string& line)
{
  const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(m_seconds);
  while (true)
  {
    if (const size_t end = m_heard.find('\n'); end != std::string::npos)
    {
      line = m_heard.substr(0, end);
      m_heard.erase(0, end + 1);
      if (line.size() > MOST_LINE ||
          !std::ranges::all_of(line, [](char c) { return c >= 0x20 && c < 0x7f; }))
        return Nonsense();
      return {};
    }
    if (m_heard.size() > MOST_LINE)
      return Nonsense();
    if (m_fd < 0)
      return "gone";
    if (m_cancelled)
    {
      // (the answer that comes later is not of what is asked next)
      Close();
      return "stopped";
    }
    pollfd wait{m_fd, POLLIN, 0};
    if (poll(&wait, 1, 100) > 0)
    {
      std::array<char, 1024> part;
      const ssize_t now = recv(m_fd, part.data(), part.size(), MSG_DONTWAIT);
      if (now > 0)
        m_heard.append(part.data(), static_cast<size_t>(now));
      else if (now == 0 || (errno != EAGAIN && errno != EINTR))
      {
        Close();
        return "gone";
      }
    }
    if (std::chrono::steady_clock::now() > until)
    {
      Close();
      return "silent";
    }
  }
}

std::string CMeterLink::Ask(std::string_view line, std::string_view first, std::string& rest,
                            std::string_view data)
{
  if (std::string wrong = Say(line, data); !wrong.empty())
    return wrong;
  if (std::string wrong = Hear(rest); !wrong.empty())
    return wrong;
  std::string_view left = rest;
  const std::string_view word = Word(left);
  if (word == "error")
  {
    static constexpr std::array<std::string_view, 16> ERRORS{
        "none",   "busy",     "wrong",  "codes",   "locked",     "gone",        "silent", "black",
        "light",  "position", "bright", "misread", "impossible", "unsupported", "file",   "internal"};
    const std::string error(Word(left));
    if (std::ranges::find(ERRORS, error) == ERRORS.end())
      return Nonsense();
    rest = std::string(left);
    return error;
  }
  if (word != first)
    return Nonsense();
  rest = std::string(left);
  return {};
}

std::string CMeterLink::Open(std::string_view codes)
{
  m_chosen.clear();
  m_file.clear();
  m_codes = codes;
  return Connect();
}

std::string CMeterLink::Connect()
{
  std::string wrong = Greet(false);
  if (wrong != "codes" || m_codes.empty())
    return wrong;
  // (each connection has a program of its own, and the one that said it may still be ending)
  for (int i = 0; i < 40; ++i)
  {
    wrong = Greet(true);
    if (wrong != "busy" || m_cancelled)
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  return wrong;
}

std::string CMeterLink::Greet(bool codes)
{
  Close();
  m_types.clear();
  m_meter = {};
  sockaddr_un to{};
  to.sun_family = AF_UNIX;
  if (m_socket.size() >= sizeof to.sun_path)
    return "absent";
  std::memcpy(to.sun_path, m_socket.c_str(), m_socket.size());
  m_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (m_fd < 0)
    return "absent";
  if (connect(m_fd, reinterpret_cast<const sockaddr*>(&to), sizeof to) != 0)
  {
    Close();
    return "absent";
  }
  std::string line;
  if (std::string wrong = Hear(line); !wrong.empty())
    return wrong == "gone" ? "busy" : wrong; // (another has it: systemd closes this one)
  if (line != "hades-meter 1")
    return Nonsense();

  std::string refused;
  if (codes)
    refused = Ask("codes " + std::to_string(m_codes.size()), "ok", line, m_codes);
  if (refused.empty())
    refused = Ask("open", "ok", line);
  if (!refused.empty())
  {
    Close();
    return refused;
  }
  std::string_view rest = line, model, black, ambient, lights, version;
  if (!Value(rest, "model", model) || !IsWord(model) || !Value(rest, "black", black) ||
      !Value(rest, "ambient", ambient) || !Value(rest, "lights", lights) ||
      (ambient != "0" && ambient != "1") || (lights != "0" && lights != "1") ||
      rest.substr(0, 8) != "version=")
    return Nonsense();
  // (these two are texts, and the last has spaces)
  rest.remove_prefix(8);
  const size_t name = rest.find("name=");
  if (name == std::string_view::npos || name > 40)
    return Nonsense();
  version = rest.substr(0, name);
  while (!version.empty() && version.back() == ' ')
    version.remove_suffix(1);
  rest.remove_prefix(name + 5);
  if (rest.empty() || rest.size() > 100)
    return Nonsense();
  m_meter.model = model;
  m_meter.name = rest;
  m_meter.version = version;
  m_meter.ambient = ambient == "1";
  m_meter.lights = lights == "1";
  if (black == "no")
    m_meter.black = Meter::Black::NO;
  else if (black == "may")
    m_meter.black = Meter::Black::MAY;
  else if (black == "must")
    m_meter.black = Meter::Black::MUST;
  else
    return Nonsense();

  if (std::string wrong = Say("types"); !wrong.empty())
    return wrong;
  while (true)
  {
    if (std::string wrong = Hear(line); !wrong.empty())
      return wrong;
    rest = line;
    const std::string_view first = Word(rest);
    size_t number = 0;
    if (!Number<size_t>(Word(rest), 0, MOST_TYPES, number))
      return Nonsense();
    if (first == "ok" && number < m_types.size() && rest.empty())
    {
      if (m_chosen.empty())
        m_chosen = m_types[number].word;
      m_meter.alike = !m_meter.lights && m_types.size() == 1 && m_types.front().word == "any";
      return {};
    }
    const std::string_view word = Word(rest);
    if (first != "type" || number != m_types.size() || !IsWord(word) || rest.empty() ||
        rest.size() > 100)
      return Nonsense();
    m_types.push_back({std::string(word), std::string(rest)});
  }
}

std::string CMeterLink::Choose(std::string_view kind)
{
  const auto has = [this](std::string_view word)
  { return std::ranges::find(m_types, word, &Type::word); };
  auto one = has(kind);
  for (std::string_view alike = Alike(kind); one == m_types.end() && !alike.empty();)
    one = has(Word(alike));
  if (one == m_types.end())
    one = has("any");
  if (one == m_types.end())
    return "unsupported";
  std::string rest;
  std::string wrong =
      Ask("type " + std::to_string(std::distance(m_types.begin(), one)), "ok", rest);
  if (wrong.empty())
  {
    m_chosen = one->word;
    m_file.clear();
  }
  return wrong;
}

std::string CMeterLink::Correct(std::string_view file, std::string& what)
{
  if (file.empty() || file.size() > MOST_FILE)
  {
    what = "size";
    return "file";
  }
  std::string wrong = Ask("correction " + std::to_string(file.size()), "ok", what, file);
  if (wrong.empty())
    m_file = file;
  return wrong;
}

std::string CMeterLink::Black()
{
  std::string rest;
  return Ask("black", "ok", rest);
}

std::string CMeterLink::Ambient(double& lux)
{
  std::string rest;
  if (std::string wrong = Ask("ambient", "lux", rest); !wrong.empty())
    return wrong;
  std::string_view left = rest;
  return Number(Word(left), 0.0, 1e6, lux) ? std::string{} : Nonsense();
}

Reading CMeterLink::Read(double* seconds)
{
  std::string rest;
  Reading reading;
  reading.error = Ask("read", "xyz", rest);
  if (!reading.error.empty())
    return reading;
  std::string_view left = rest;
  for (double& one : reading.xyz)
    if (!Number(Word(left), -5.0, 100000.0, one))
      return {Nonsense(), {}};
  int took = 0;
  if (!Number(Word(left), 0, 600000, took) || !left.empty())
    return {Nonsense(), {}};
  if (seconds)
    *seconds = took / 1000.0;
  return reading;
}

std::string CMeterLink::Again()
{
  const Meter meter = m_meter;
  const std::string kind = m_chosen, file = m_file;
  std::string wrong = Connect();
  // (another one: what was read with the first is of no use with it)
  if (wrong.empty() && m_meter.model != meter.model)
    wrong = "another";
  if (wrong.empty() && !kind.empty())
    wrong = Choose(kind);
  if (std::string what; wrong.empty() && !file.empty())
    wrong = Correct(file, what);
  if (!wrong.empty())
  {
    // (for the next time that it is asked)
    Close();
    m_meter = meter;
    m_chosen = kind;
    m_file = file;
  }
  return wrong;
}

} // namespace KODI::WINDOWING::GBM::MEASURE
