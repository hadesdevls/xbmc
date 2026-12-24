/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ProjectorLink.h"

#include "ProjectorCommands.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace PROJECTOR
{

namespace
{
int64_t NowMs()
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::string Hex2(int value)
{
  char text[8];
  std::snprintf(text, sizeof(text), "%02X", value & 0xFF);
  return text;
}

//! JVC: the start of every message to and from the projector after its two first letters
const std::string JVC_UNIT("\x89\x01", 2);
const std::string JVC_SALT = "JVCKWPJ";

//! the picture modes of JVC's protocol (PMPM), of all its series of 2012 to 2025; a model takes the
//! ones it has, and refuses the others
const std::vector<ModeName> JVC_MODES = {
    {0x00, "Film"},
    {0x01, "Cinema"},
    {0x02, "Animation"},
    {0x03, "Natural"},
    {0x04, "HDR10 (HDR on the models of 2017)"},
    {0x06, "THX"},
    {0x0B, "Frame Adapt HDR"},
    {0x0C, "User 1 (SDR 1 on the NZ500 and NZ700)"},
    {0x0D, "User 2 (SDR 2 on the NZ500 and NZ700)"},
    {0x0E, "User 3 (HDR 1 on the NZ500 and NZ700)"},
    {0x0F, "User 4 (HDR 2 on the NZ500 and NZ700)"},
    {0x10, "User 5"},
    {0x11, "User 6"},
    {0x14, "HLG"},
    {0x15, "HDR10+"},
    {0x16, "Pana_PQ"},
    {0x17, "Filmmaker Mode"},
    {0x18, "Frame Adapt HDR2"},
    {0x19, "Frame Adapt HDR3"},
    {0x1B, "Vivid"},
    {0x1C, "Natural (low latency)"},
    {0x1D, "HDR10 (low latency)"},
    {0x1E, "HLG (low latency)"},
};

//! Sony ADCP: the picture modes (picture_mode), the code Hades keeps for each and the projector's word
struct AdcpMode
{
  int code;
  const char* name;
  const char* word;
};
const AdcpMode ADCP_MODES[] = {
    {1, "Cinema Film 1", "cinema_film1"},
    {2, "Cinema Film 2", "cinema_film2"},
    {3, "Reference", "reference"},
    {4, "TV", "tv"},
    {5, "Photo", "photo"},
    {6, "Game", "game"},
    {7, "Bright Cinema", "brt_cinema"},
    {8, "Bright TV", "brt_tv"},
    {9, "User", "user"},
    {10, "User 1", "user1"},
    {11, "User 2", "user2"},
    {12, "User 3", "user3"},
};
std::vector<ModeName> AdcpModes()
{
  std::vector<ModeName> modes;
  for (const auto& mode : ADCP_MODES)
    modes.push_back({mode.code, mode.name});
  return modes;
}
//! Sony ADCP: the picture positions (pic_pos_sel), memory 1 to 7
const char* const ADCP_POSITIONS[] = {"1.85_1",  "2.35_1",  "custom1", "custom2",
                                      "custom3", "custom4", "custom5"};
const char* const ADCP_POSITION_NAMES[] = {"1.85:1",   "2.35:1",   "Custom 1", "Custom 2",
                                           "Custom 3", "Custom 4", "Custom 5"};

//! Sony SDCP: the calibration presets of the 4K home cinema models (item 0x0002)
const std::vector<ModeName> SDCP_MODES = {
    {0x00, "Cinema Film 1"}, {0x01, "Cinema Film 2"}, {0x02, "Reference"},     {0x03, "TV"},
    {0x04, "Photo"},         {0x05, "Game"},          {0x06, "Bright Cinema"}, {0x07, "Bright TV"},
    {0x08, "User"},
};
const char* const SDCP_POSITION_NAMES[] = {"1.85:1", "2.35:1", "Custom 1", "Custom 2", "Custom 3"};
constexpr uint16_t SDCP_POWER = 0x0102;
constexpr uint16_t SDCP_POSITION = 0x0066;
constexpr uint16_t SDCP_PRESET = 0x0002;

//! Epson: the colour modes of ESC/VP21 (CMODE) of its home cinema models; a model takes the ones it
//! has, and refuses the others
const std::vector<ModeName> EPSON_MODES = {
    {0x00, "Auto"},
    {0x06, "Dynamic"},
    {0x0C, "Bright Cinema"},
    {0x07, "Natural"},
    {0x15, "Cinema"},
    {0x22, "Digital Cinema"},
    {0x13, "THX"},
    {0x05, "Theatre"},
    {0x09, "Theatre Black 1"},
    {0x0A, "Theatre Black 2"},
    {0x0D, "Game"},
    {0x16, "Stage"},
    {0x0B, "x.v.Color"},
    {0x20, "B&W Cinema"},
    {0x21, "Adobe RGB"},
    {0x17, "3D Cinema"},
    {0x18, "3D Dynamic"},
    {0x19, "3D THX"},
};

const std::string EPSON_NAME = "ESC/VP.net";
} // namespace

Brand BrandOf(int value)
{
  switch (value)
  {
    case 1:
      return Brand::JVC;
    case 2:
      return Brand::SONY_ADCP;
    case 3:
      return Brand::SONY_SDCP;
    case 4:
      return Brand::EPSON;
    default:
      return Brand::NONE;
  }
}

const char* BrandName(Brand brand)
{
  switch (brand)
  {
    case Brand::JVC:
      return "JVC";
    case Brand::SONY_ADCP:
      return "Sony (ADCP)";
    case Brand::SONY_SDCP:
      return "Sony (SDCP)";
    case Brand::EPSON:
      return "Epson";
    case Brand::NONE:
      break;
  }
  return "none";
}

uint16_t DefaultPort(Brand brand)
{
  switch (brand)
  {
    case Brand::JVC:
      return 20554;
    case Brand::SONY_ADCP:
      return 53595;
    case Brand::SONY_SDCP:
      return 53484;
    case Brand::EPSON:
      return 3629;
    case Brand::NONE:
      break;
  }
  return 0;
}

const char* PowerName(Power power)
{
  switch (power)
  {
    case Power::ON:
      return "on";
    case Power::STANDBY:
      return "standby";
    case Power::WARMING:
      return "warming up";
    case Power::COOLING:
      return "cooling down";
    case Power::ERROR:
      return "error";
    case Power::UNKNOWN:
      break;
  }
  return "unknown";
}

const char* FailureName(Failure failure)
{
  switch (failure)
  {
    case Failure::NONE:
      return "done";
    case Failure::ADDRESS:
      return "not an IP address";
    case Failure::UNREACHABLE:
      return "no connection";
    case Failure::BUSY:
      return "busy with another connection";
    case Failure::PASSWORD_NEEDED:
      return "a password is needed";
    case Failure::PASSWORD_REFUSED:
      return "the password was refused";
    case Failure::NO_ANSWER:
      return "no answer in time";
    case Failure::REJECTED:
      return "the command was refused";
    case Failure::PROTOCOL:
      return "an answer that is not of its protocol";
    case Failure::NOT_AVAILABLE:
      return "not available with this protocol";
    case Failure::STOPPED:
      return "stopped";
  }
  return "?";
}

const std::vector<ModeName>& ModesOf(Brand brand)
{
  static const std::vector<ModeName> none;
  static const std::vector<ModeName> adcp = AdcpModes();
  switch (brand)
  {
    case Brand::JVC:
      return JVC_MODES;
    case Brand::SONY_ADCP:
      return adcp;
    case Brand::SONY_SDCP:
      return SDCP_MODES;
    case Brand::EPSON:
      return EPSON_MODES;
    case Brand::NONE:
      break;
  }
  return none;
}

const char* ModeNameOf(Brand brand, int code)
{
  for (const auto& mode : ModesOf(brand))
    if (mode.code == code)
      return mode.name;
  return nullptr;
}

int MemoriesOf(Brand brand)
{
  switch (brand)
  {
    case Brand::JVC:
    case Brand::EPSON:
      return 10;
    case Brand::SONY_ADCP:
      return 7;
    case Brand::SONY_SDCP:
      return 5;
    case Brand::NONE:
      break;
  }
  return 0;
}

const char* MemoryOwnName(Brand brand, int memory)
{
  if (memory < 1 || memory > MemoriesOf(brand))
    return "";
  if (brand == Brand::SONY_ADCP)
    return ADCP_POSITION_NAMES[memory - 1];
  if (brand == Brand::SONY_SDCP)
    return SDCP_POSITION_NAMES[memory - 1];
  return "";
}

int AnamorphicModesOf(Brand brand)
{
  // (JVC's INVS: Off and A to D on the models of 2024 and 2025; see ProjectorLink.h)
  return brand == Brand::JVC ? 5 : 0;
}

const char* AnamorphicName(int value)
{
  static const char* const NAMES[] = {"Off", "A", "B", "C", "D"};
  return value >= 0 && value < 5 ? NAMES[value] : "";
}

Address ReadAddress(const std::string& text)
{
  Address address;
  if (text.empty() || text.size() > 64)
    return address;
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_flags = AI_NUMERICHOST;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* found = nullptr;
  if (getaddrinfo(text.c_str(), nullptr, &hints, &found) != 0 || !found)
    return address;
  address.valid = true;
  const auto v4home = [](uint32_t a)
  {
    return (a >> 24) == 10 || (a >> 20) == ((172u << 4) | 1u) ||
           (a >> 16) == ((192u << 8) | 168u) || (a >> 16) == ((169u << 8) | 254u);
  };
  if (found->ai_family == AF_INET)
  {
    const auto* in = reinterpret_cast<const sockaddr_in*>(found->ai_addr);
    address.home = v4home(ntohl(in->sin_addr.s_addr));
  }
  else if (found->ai_family == AF_INET6)
  {
    const auto* in6 = reinterpret_cast<const sockaddr_in6*>(found->ai_addr);
    const uint8_t* b = in6->sin6_addr.s6_addr;
    // fc00::/7 (unique local), fe80::/10 (link-local), and an IPv4 address in IPv6 (::ffff:a.b.c.d)
    if ((b[0] & 0xFE) == 0xFC || (b[0] == 0xFE && (b[1] & 0xC0) == 0x80))
      address.home = true;
    else if (IN6_IS_ADDR_V4MAPPED(&in6->sin6_addr))
      address.home = v4home((uint32_t(b[12]) << 24) | (uint32_t(b[13]) << 16) |
                            (uint32_t(b[14]) << 8) | b[15]);
  }
  else
    address.valid = false;
  freeaddrinfo(found);
  return address;
}

namespace
{
//! what Kodi reads as something else than a letter in the texts that it shows: [B], $INFO[...], and {0} where one is filled
constexpr std::string_view NOT_LETTERS = "[]{}$";
} // namespace

std::string NameSaid(std::string_view said, size_t most)
{
  std::string name;
  for (const char c : said)
    if (c >= 0x20 && c < 0x7F && c != '$')
      name += c == '[' || c == '{' ? '(' : c == ']' || c == '}' ? ')' : c;
  name.erase(0, std::min(name.find_first_not_of(' '), name.size()));
  if (name.size() > most)
    name.resize(most);
  while (!name.empty() && name.back() == ' ')
    name.pop_back();
  return name;
}

std::string Printable(const std::string& bytes)
{
  std::string text;
  for (const unsigned char c : std::string_view(bytes).substr(0, MOST_SAID))
  {
    if (c == '\\')
      text += "\\\\";
    else if (c >= 0x20 && c < 0x7F && NOT_LETTERS.find(static_cast<char>(c)) == std::string_view::npos)
      text += static_cast<char>(c);
    else if (c == '\n')
      text += "\\n";
    else if (c == '\r')
      text += "\\r";
    else
    {
      char hex[8];
      std::snprintf(hex, sizeof(hex), "\\x%02X", c);
      text += hex;
    }
  }
  if (bytes.size() > MOST_SAID)
    text += "... (" + std::to_string(bytes.size()) + " bytes)";
  return text;
}

// ------------------------------------------------------------------------------------ the session

CSession::CSession(Brand brand,
                   std::string address,
                   uint16_t port,
                   std::string password,
                   Sha256Hex sha256,
                   Log log,
                   const std::atomic<bool>* stop,
                   Timeouts timeouts)
  : m_brand(brand),
    m_address(std::move(address)),
    m_port(port),
    m_password(std::move(password)),
    m_sha256(std::move(sha256)),
    m_log(std::move(log)),
    m_stop(stop),
    m_timeouts(timeouts)
{
}

CSession::~CSession()
{
  Disconnect();
}

void CSession::Say(const std::string& line) const
{
  Say(m_saying, line);
}

void CSession::Say(Line kind, const std::string& line) const
{
  if (m_log)
    m_log(kind, line);
}

Result CSession::Connect()
{
  Disconnect();
  if (m_stop && *m_stop)
    return {Failure::STOPPED, ""};
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* found = nullptr;
  const std::string port = std::to_string(m_port);
  if (getaddrinfo(m_address.c_str(), port.c_str(), &hints, &found) != 0 || !found)
    return {Failure::ADDRESS, m_address};
  m_fd = socket(found->ai_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_TCP);
  if (m_fd < 0)
  {
    freeaddrinfo(found);
    return {Failure::UNREACHABLE, std::string("socket: ") + std::strerror(errno)};
  }
  int one = 1;
  setsockopt(m_fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  const int r = connect(m_fd, found->ai_addr, found->ai_addrlen);
  freeaddrinfo(found);
  if (r != 0 && errno != EINPROGRESS)
  {
    const std::string why = std::strerror(errno);
    Disconnect();
    return {Failure::UNREACHABLE, why};
  }
  if (r != 0)
  {
    Result waited = Wait(POLLOUT, m_timeouts.connectMs);
    if (!waited.Ok())
    {
      Disconnect();
      if (waited.failure == Failure::NO_ANSWER)
        waited = {Failure::UNREACHABLE,
                  "no connection within " + std::to_string(m_timeouts.connectMs) + " ms"};
      return waited;
    }
    int error = 0;
    socklen_t length = sizeof(error);
    if (getsockopt(m_fd, SOL_SOCKET, SO_ERROR, &error, &length) != 0 || error != 0)
    {
      Disconnect();
      return {Failure::UNREACHABLE, std::strerror(error ? error : errno)};
    }
  }
  m_buffer.clear();
  Say(Line::LINK, "connected to " + m_address + " port " + port);
  m_saying = Line::QUESTION;
  return {};
}

void CSession::Disconnect()
{
  if (m_fd >= 0)
  {
    close(m_fd);
    m_fd = -1;
  }
  m_buffer.clear();
}

Result CSession::Wait(short events, int timeoutMs)
{
  int64_t end = NowMs() + timeoutMs;
  if (m_endByMs)
    end = std::min(end, m_endByMs);
  while (true)
  {
    if (m_stop && *m_stop)
      return {Failure::STOPPED, ""};
    const int64_t left = end - NowMs();
    if (left <= 0)
      return {Failure::NO_ANSWER, ""};
    pollfd p{m_fd, events, 0};
    const int r = poll(&p, 1, static_cast<int>(std::min<int64_t>(left, 100)));
    if (r < 0 && errno != EINTR)
      return {Failure::UNREACHABLE, std::string("poll: ") + std::strerror(errno)};
    if (r > 0)
    {
      if (p.revents & (events | POLLHUP | POLLERR))
        return {};
    }
  }
}

Result CSession::Send(const std::string& bytes, const std::string& said)
{
  Say("sent: " + said);
  size_t done = 0;
  while (done < bytes.size())
  {
    Result waited = Wait(POLLOUT, m_timeouts.answerMs);
    if (!waited.Ok())
      return waited;
    const ssize_t n = send(m_fd, bytes.data() + done, bytes.size() - done, MSG_NOSIGNAL);
    if (n < 0)
    {
      if (errno == EAGAIN || errno == EINTR)
        continue;
      return {Failure::UNREACHABLE, std::string("send: ") + std::strerror(errno)};
    }
    done += static_cast<size_t>(n);
  }
  return {};
}

Result CSession::Fill(int64_t endMs)
{
  if (m_fd < 0)
    return {Failure::UNREACHABLE, "not connected"};
  while (true)
  {
    Result waited = Wait(POLLIN, static_cast<int>(std::max<int64_t>(0, endMs - NowMs())));
    if (!waited.Ok())
    {
      if (waited.failure == Failure::NO_ANSWER && !m_buffer.empty())
        waited.detail = "an answer cut short: " + Printable(m_buffer);
      return waited;
    }
    char chunk[512];
    const ssize_t r = recv(m_fd, chunk, sizeof(chunk), 0);
    if (r == 0)
      return {Failure::NO_ANSWER, "the projector closed the connection" +
                                      (m_buffer.empty() ? "" : " after " + Printable(m_buffer))};
    if (r < 0)
    {
      if (errno == EAGAIN || errno == EINTR)
        continue;
      return {Failure::UNREACHABLE, std::string("recv: ") + std::strerror(errno)};
    }
    m_buffer.append(chunk, static_cast<size_t>(r));
    return {};
  }
}

Result CSession::ReadExact(size_t n, int timeoutMs, std::string& out)
{
  const int64_t end = NowMs() + timeoutMs;
  while (m_buffer.size() < n)
  {
    Result read = Fill(end);
    if (!read.Ok())
      return read;
  }
  out = m_buffer.substr(0, n);
  m_buffer.erase(0, n);
  return {};
}

Result CSession::ReadUntil(const std::string& until, size_t max, int timeoutMs, std::string& out)
{
  const int64_t end = NowMs() + timeoutMs;
  while (true)
  {
    const size_t at = m_buffer.find_first_of(until);
    if (at != std::string::npos && at < max)
    {
      out = m_buffer.substr(0, at + 1);
      m_buffer.erase(0, at + 1);
      return {};
    }
    if (m_buffer.size() >= max)
      return {Failure::PROTOCOL, "an answer too long: " + Printable(m_buffer.substr(0, 64))};
    Result read = Fill(end);
    if (!read.Ok())
      return read;
  }
}

void CSession::Gap()
{
  while (NowMs() < m_nextSendMs)
  {
    if (m_stop && *m_stop)
      return;
    std::this_thread::sleep_for(
        std::chrono::milliseconds(std::min<int64_t>(100, m_nextSendMs - NowMs())));
  }
}

Result CSession::Open()
{
  m_open = false;
  if (!ReadAddress(m_address).valid)
    return {Failure::ADDRESS, m_address};
  Result result;
  switch (m_brand)
  {
    case Brand::JVC:
      result = OpenJvc();
      break;
    case Brand::EPSON:
      result = OpenEpson();
      break;
    case Brand::SONY_ADCP:
    {
      // (one command a connection: the connection and its password are tried with a reading)
      std::string answer;
      result = AdcpCommand("power_status ?", m_timeouts.answerMs, answer);
      if (result.failure == Failure::REJECTED)
        result = {};
      break;
    }
    case Brand::SONY_SDCP:
      result = Connect();
      Disconnect();
      break;
    case Brand::NONE:
      result = {Failure::NOT_AVAILABLE, "no projector chosen"};
      break;
  }
  m_open = result.Ok();
  return result;
}

void CSession::Close()
{
  if (m_fd >= 0)
    Say(Line::LINK, "closed");
  Disconnect();
  m_open = false;
}

// ------------------------------------------------------------------------------------------- JVC

Result CSession::OpenJvc()
{
  Result result = Connect();
  if (!result.Ok())
    return result;
  std::string greeting;
  result = ReadExact(5, m_timeouts.answerMs, greeting);
  if (!result.Ok())
    return result;
  Say("received: " + Printable(greeting));
  if (greeting == "PJ_NG")
    return {Failure::BUSY, "PJ_NG"};
  if (greeting != "PJ_OK")
    return {Failure::PROTOCOL, Printable(greeting)};
  const auto plain = [this]
  {
    std::string padded = m_password;
    if (padded.size() < 16)
      padded.resize(16, '\0');
    return padded;
  };
  const auto ask = [this](const std::string& bytes, const std::string& said, std::string& answer)
  {
    Result r = Send(bytes, said);
    if (r.Ok())
      r = ReadExact(5, m_timeouts.answerMs, answer);
    if (r.Ok())
      Say("received: " + Printable(answer));
    return r;
  };
  std::string answer;
  if (m_password.empty())
  {
    result = ask("PJREQ", "PJREQ", answer);
    if (!result.Ok())
      return result;
    if (answer == "PJNAK")
      return {Failure::PASSWORD_NEEDED, "PJNAK"};
  }
  else
  {
    // the form that was let in last first; after a PJNAK, the other one, once
    const bool hashFirst = m_preferHashed && m_sha256;
    const std::string first = hashFirst ? m_sha256(m_password + JVC_SALT) : plain();
    result =
        ask("PJREQ_" + first, hashFirst ? "PJREQ_(password, hashed)" : "PJREQ_(password)", answer);
    if (!result.Ok())
      return result;
    m_hashed = hashFirst;
    if (answer == "PJNAK" && (hashFirst || m_sha256))
    {
      const std::string second = hashFirst ? plain() : m_sha256(m_password + JVC_SALT);
      result = ask("PJREQ_" + second, hashFirst ? "PJREQ_(password)" : "PJREQ_(password, hashed)",
                   answer);
      if (!result.Ok())
        return result;
      m_hashed = !hashFirst;
    }
    if (answer == "PJNAK")
      return {Failure::PASSWORD_REFUSED, "PJNAK"};
  }
  if (answer != "PJACK")
    return {Failure::PROTOCOL, Printable(answer)};
  return {};
}

Result CSession::JvcOperation(const std::string& code, const std::string& value, int timeoutMs)
{
  if (!m_open || m_fd < 0)
    return {Failure::UNREACHABLE, "not connected"};
  Gap();
  m_saying = Line::CHANGE;
  const std::string message = "!" + JVC_UNIT + code + value + "\n";
  Result result = Send(message, Printable(message));
  if (!result.Ok())
    return result;
  std::string ack;
  result = ReadUntil("\n", 64, timeoutMs, ack);
  m_nextSendMs = NowMs() + m_timeouts.gapMs;
  if (!result.Ok())
    return result;
  Say("received: " + Printable(ack));
  if (ack != "\x06" + JVC_UNIT + code.substr(0, 2) + "\n")
    return {Failure::PROTOCOL, Printable(ack)};
  return {};
}

Result CSession::JvcReference(const std::string& code, std::string& value, int timeoutMs)
{
  if (timeoutMs <= 0)
    timeoutMs = m_timeouts.answerMs;
  if (!m_open || m_fd < 0)
    return {Failure::UNREACHABLE, "not connected"};
  Gap();
  m_saying = Line::QUESTION;
  const std::string message = "?" + JVC_UNIT + code + "\n";
  Result result = Send(message, Printable(message));
  if (!result.Ok())
    return result;
  std::string ack;
  result = ReadUntil("\n", 64, timeoutMs, ack);
  if (result.Ok())
  {
    Say("received: " + Printable(ack));
    if (ack != "\x06" + JVC_UNIT + code.substr(0, 2) + "\n")
      result = {Failure::PROTOCOL, Printable(ack)};
  }
  std::string answer;
  if (result.Ok())
    result = ReadUntil("\n", 128, timeoutMs, answer);
  m_nextSendMs = NowMs() + 100;
  if (!result.Ok())
    return result;
  Say("received: " + Printable(answer));
  // (the answer: "@" 0x89 0x01, the two letters of the code, the value; some older models answer
  // with the head of an acknowledgement and the value)
  const std::string head = JVC_UNIT + code.substr(0, 2);
  if (answer.size() < 1 + head.size() + 1 || (answer[0] != '@' && answer[0] != '\x06') ||
      answer.compare(1, head.size(), head) != 0 || answer.size() == 1 + head.size() + 1)
    return {Failure::PROTOCOL, Printable(answer)};
  value = answer.substr(1 + head.size(), answer.size() - 2 - head.size());
  return {};
}

// ------------------------------------------------------------------------------------- Sony ADCP

Result CSession::AdcpCommand(const std::string& command, int timeoutMs, std::string& answer)
{
  Gap();
  Result result = Connect();
  if (!result.Ok())
    return result;
  std::string line;
  result = ReadUntil("\n", 256, m_timeouts.answerMs, line);
  if (!result.Ok())
  {
    Disconnect();
    return result;
  }
  Say("received: " + Printable(line));
  const auto trim = [](std::string s)
  {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' '))
      s.pop_back();
    return s;
  };
  const std::string challenge = trim(line);
  if (challenge != "NOKEY")
  {
    if (challenge.empty() || challenge.size() > 128)
    {
      Disconnect();
      return {Failure::PROTOCOL, Printable(line)};
    }
    if (m_password.empty() || !m_sha256)
    {
      Disconnect();
      return {Failure::PASSWORD_NEEDED, "the projector asks for its ADCP password"};
    }
    result = Send(m_sha256(challenge + m_password) + "\r\n", "(password, hashed)\\r\\n");
    if (result.Ok())
      result = ReadUntil("\n", 256, m_timeouts.answerMs, line);
    if (!result.Ok())
    {
      Disconnect();
      return result;
    }
    Say("received: " + Printable(line));
    const std::string reply = trim(line);
    if (reply == "err_auth")
    {
      Disconnect();
      return {Failure::PASSWORD_REFUSED, reply};
    }
    if (reply != "ok" && reply != "OK")
    {
      Disconnect();
      return {Failure::PROTOCOL, Printable(line)};
    }
  }
  m_saying = command.ends_with('?') ? Line::QUESTION : Line::CHANGE;
  result = Send(command + "\r\n", Printable(command + "\r\n"));
  if (result.Ok())
    result = ReadUntil("\n", 1024, timeoutMs, line);
  Disconnect();
  Say(Line::LINK, "closed");
  m_nextSendMs = NowMs() + m_timeouts.gapMs / 2;
  if (!result.Ok())
    return result;
  Say("received: " + Printable(line));
  answer = trim(line);
  if (answer.compare(0, 4, "err_") == 0)
    return {Failure::REJECTED, Printable(answer)};
  return {};
}

// ------------------------------------------------------------------------------------- Sony SDCP

namespace
{
//! the bytes of a request or an answer of SDCP as the log says them: the community, bytes 2 to 5 of
//! the header (the password field, which the projector says back), as "(community)", also where
//! only a part of the header came
std::string SdcpPrintable(const std::string& bytes)
{
  if (bytes.size() <= 2)
    return Printable(bytes);
  return Printable(bytes.substr(0, 2)) + "(community)" +
         (bytes.size() > 6 ? Printable(bytes.substr(6)) : std::string());
}
} // namespace

Result CSession::SdcpRequest(
    bool set, uint16_t item, uint16_t data, int timeoutMs, uint16_t& answer)
{
  Gap();
  Result result = Connect();
  if (!result.Ok())
    return result;
  std::string community = m_password.empty() ? "SONY" : m_password;
  community.resize(4, '\0');
  std::string request("\x02\x0A", 2);
  request += community;
  request += static_cast<char>(set ? 0x00 : 0x01);
  request += static_cast<char>(item >> 8);
  request += static_cast<char>(item & 0xFF);
  if (set)
  {
    request += static_cast<char>(2);
    request += static_cast<char>(data >> 8);
    request += static_cast<char>(data & 0xFF);
  }
  else
    request += static_cast<char>(0);
  m_saying = set ? Line::CHANGE : Line::QUESTION;
  result = Send(request, SdcpPrintable(request));
  std::string head;
  if (result.Ok())
    result = ReadExact(10, timeoutMs, head);
  std::string body;
  if (result.Ok())
    result = ReadExact(static_cast<unsigned char>(head[9]), m_timeouts.answerMs, body);
  // the projector says the community back in its header: a header that came only in part (an
  // answer cut short, a connection closed) is said in the detail of the failure without it, as the
  // log of the control and its notices show that detail
  if (!result.Ok() && head.empty() && !m_buffer.empty())
  {
    const std::string plain = Printable(m_buffer);
    const size_t at = result.detail.find(plain);
    if (at != std::string::npos)
      result.detail.replace(at, plain.size(), SdcpPrintable(m_buffer));
  }
  Disconnect();
  m_nextSendMs = NowMs() + m_timeouts.gapMs / 2;
  if (!result.Ok())
    return result;
  Say("received: " + SdcpPrintable(head + body));
  if (head[0] != 0x02 || head[1] != 0x0A || static_cast<unsigned char>(head[7]) != (item >> 8) ||
      static_cast<unsigned char>(head[8]) != (item & 0xFF))
    return {Failure::PROTOCOL, SdcpPrintable(head + body)};
  if (body.size() >= 2)
    answer = static_cast<uint16_t>((static_cast<unsigned char>(body[0]) << 8) |
                                   static_cast<unsigned char>(body[1]));
  if (head[6] != 0x01)
  {
    // (an error code of SDCP: 0x0101 a command it does not know, 0x0102 a data size it does not
    // take, 0x0103 a selection it does not have, 0x0104 a value out of range, 0x0201 the community
    // is not its own, ...)
    char code[16];
    std::snprintf(code, sizeof(code), "0x%04X", answer);
    if (answer == 0x0201)
      return {Failure::PASSWORD_REFUSED, std::string("SDCP error ") + code + " (community)"};
    return {Failure::REJECTED, std::string("SDCP error ") + code};
  }
  return {};
}

// ----------------------------------------------------------------------------------------- Epson

Result CSession::OpenEpson()
{
  Result result = Connect();
  if (!result.Ok())
    return result;
  std::string hello = EPSON_NAME;
  hello += static_cast<char>(0x10); // version 1.0
  hello += static_cast<char>(0x03); // connect
  hello += std::string(2, '\0'); // reserved
  hello += static_cast<char>(0x00); // a request
  std::string said = Printable(hello);
  if (m_password.empty())
    hello += static_cast<char>(0);
  else
  {
    hello += static_cast<char>(1);
    std::string password = m_password.substr(0, 16);
    password.resize(16, '\0');
    hello += static_cast<char>(0x01); // the password header
    hello += static_cast<char>(0x01);
    hello += password;
    said += "\\x01 + header \\x01\\x01(password)";
  }
  if (m_password.empty())
    said += "\\x00";
  result = Send(hello, said);
  std::string answer;
  if (result.Ok())
    result = ReadExact(16, m_timeouts.answerMs, answer);
  if (!result.Ok())
    return result;
  Say("received: " + Printable(answer));
  if (answer.compare(0, EPSON_NAME.size(), EPSON_NAME) != 0 || answer[10] != 0x10 ||
      answer[11] != 0x03)
    return {Failure::PROTOCOL, Printable(answer)};
  // (headers that come with the answer: read and left aside)
  const unsigned int headers = static_cast<unsigned char>(answer[15]);
  if (headers > 0)
  {
    std::string rest;
    result = ReadExact(18 * headers, m_timeouts.answerMs, rest);
    if (!result.Ok())
      return result;
  }
  switch (static_cast<unsigned char>(answer[14]))
  {
    case 0x20:
      return {};
    case 0x41:
      return {Failure::PASSWORD_NEEDED, "status 0x41"};
    case 0x43:
      return {Failure::PASSWORD_REFUSED, "status 0x43"};
    case 0x53:
      return {Failure::BUSY, "status 0x53"};
    default:
      return {Failure::PROTOCOL, "status 0x" + Hex2(answer[14])};
  }
}

Result CSession::EpsonCommand(const std::string& command, int timeoutMs, std::string& answer)
{
  if (!m_open || m_fd < 0)
    return {Failure::UNREACHABLE, "not connected"};
  Gap();
  m_saying = command.ends_with('?') ? Line::QUESTION : Line::CHANGE;
  Result result = Send(command + "\r", Printable(command + "\r"));
  std::string line;
  if (result.Ok())
    result = ReadUntil(":", 1024, timeoutMs, line);
  m_nextSendMs = NowMs() + m_timeouts.gapMs;
  if (!result.Ok())
    return result;
  Say("received: " + Printable(line));
  answer = line.substr(0, line.size() - 1);
  while (!answer.empty() && (answer.back() == '\r' || answer.back() == '\n'))
    answer.pop_back();
  if (answer == "ERR")
    return {Failure::REJECTED, "ERR"};
  return {};
}

// -------------------------------------------------------------------------------------- commands

Result CSession::GetPower(Power& power)
{
  power = Power::UNKNOWN;
  switch (m_brand)
  {
    case Brand::JVC:
    {
      std::string value;
      Result result = JvcReference("PW", value);
      if (!result.Ok())
        return result;
      if (value == "0")
        power = Power::STANDBY;
      else if (value == "1")
        power = Power::ON;
      else if (value == "2")
        power = Power::COOLING;
      else if (value == "3")
        power = Power::WARMING;
      else if (value == "4")
        power = Power::ERROR;
      else
        return {Failure::PROTOCOL, "power " + Printable(value)};
      return {};
    }
    case Brand::SONY_ADCP:
    {
      std::string answer;
      Result result = AdcpCommand("power_status ?", m_timeouts.answerMs, answer);
      if (!result.Ok())
        return result;
      if (answer == "\"on\"")
        power = Power::ON;
      else if (answer == "\"standby\"")
        power = Power::STANDBY;
      else if (answer == "\"startup\"")
        power = Power::WARMING;
      else if (answer == "\"cooling1\"" || answer == "\"cooling2\"")
        power = Power::COOLING;
      else
        return {Failure::PROTOCOL, "power " + Printable(answer)};
      return {};
    }
    case Brand::SONY_SDCP:
    {
      uint16_t value = 0;
      Result result = SdcpRequest(false, SDCP_POWER, 0, m_timeouts.answerMs, value);
      if (!result.Ok())
        return result;
      if (value == 0 || value == 8)
        power = Power::STANDBY;
      else if (value == 1 || value == 2)
        power = Power::WARMING;
      else if (value == 3)
        power = Power::ON;
      else if (value >= 4 && value <= 7)
        power = Power::COOLING;
      else
        return {Failure::PROTOCOL, "power " + std::to_string(value)};
      return {};
    }
    case Brand::EPSON:
    {
      std::string answer;
      Result result = EpsonCommand("PWR?", m_timeouts.answerMs, answer);
      if (!result.Ok())
        return result;
      if (answer == "PWR=01")
        power = Power::ON;
      else if (answer == "PWR=00" || answer == "PWR=04")
        power = Power::STANDBY;
      else if (answer == "PWR=02")
        power = Power::WARMING;
      else if (answer == "PWR=03")
        power = Power::COOLING;
      else if (answer == "PWR=05")
        power = Power::ERROR;
      else
        return {Failure::PROTOCOL, "power " + Printable(answer)};
      return {};
    }
    case Brand::NONE:
      break;
  }
  return {Failure::NOT_AVAILABLE, "no projector chosen"};
}

Result CSession::GetModel(std::string& model)
{
  model.clear();
  if (m_brand == Brand::JVC)
  {
    std::string value;
    Result result = JvcReference("MD", value);
    if (!result.Ok())
      return result;
    // ("ILAFPJ -- B8A2": the code of the model after the name of the protocol)
    size_t at = value.compare(0, 6, "ILAFPJ") == 0 ? 6 : 0;
    while (at < value.size() && (value[at] == ' ' || value[at] == '-'))
      at++;
    model = NameSaid(std::string_view(value).substr(at), MOST_MODEL);
    return {};
  }
  if (m_brand == Brand::SONY_ADCP)
  {
    std::string answer;
    Result result = AdcpCommand("modelname ?", m_timeouts.answerMs, answer);
    if (!result.Ok())
      return result;
    if (answer.size() >= 2 && answer.front() == '"' && answer.back() == '"')
      answer = answer.substr(1, answer.size() - 2);
    model = NameSaid(answer, MOST_MODEL);
    return {};
  }
  return {Failure::NOT_AVAILABLE, "the protocol has no reading of the model"};
}

Result CSession::SetLensMemory(int memory)
{
  if (memory < 1 || memory > MemoriesOf(m_brand))
    return {Failure::NOT_AVAILABLE,
            "no lens memory " + std::to_string(memory) + " with " + BrandName(m_brand)};
  switch (m_brand)
  {
    case Brand::JVC:
      return JvcOperation("INML", std::to_string(memory - 1), m_timeouts.lensMs);
    case Brand::SONY_ADCP:
    {
      std::string answer;
      Result result = AdcpCommand(std::string("pic_pos_sel \"") + ADCP_POSITIONS[memory - 1] + "\"",
                                  m_timeouts.lensMs, answer);
      if (result.Ok() && answer != "ok")
        return {Failure::PROTOCOL, Printable(answer)};
      return result;
    }
    case Brand::SONY_SDCP:
    {
      uint16_t answer = 0;
      return SdcpRequest(true, SDCP_POSITION, static_cast<uint16_t>(memory - 1), m_timeouts.lensMs,
                         answer);
    }
    case Brand::EPSON:
    {
      std::string answer;
      Result result = EpsonCommand("POPLP " + Hex2(memory), m_timeouts.lensMs, answer);
      if (result.Ok() && !answer.empty())
        return {Failure::PROTOCOL, Printable(answer)};
      return result;
    }
    case Brand::NONE:
      break;
  }
  return {Failure::NOT_AVAILABLE, "no projector chosen"};
}

Result CSession::SetPictureMode(int code)
{
  if (!ModeNameOf(m_brand, code))
    return {Failure::NOT_AVAILABLE,
            "no picture mode " + std::to_string(code) + " with " + BrandName(m_brand)};
  switch (m_brand)
  {
    case Brand::JVC:
      return JvcOperation("PMPM", Hex2(code), m_timeouts.modeMs);
    case Brand::SONY_ADCP:
    {
      for (const auto& mode : ADCP_MODES)
        if (mode.code == code)
        {
          std::string answer;
          Result result = AdcpCommand(std::string("picture_mode \"") + mode.word + "\"",
                                      m_timeouts.modeMs, answer);
          if (result.Ok() && answer != "ok")
            return {Failure::PROTOCOL, Printable(answer)};
          return result;
        }
      break;
    }
    case Brand::SONY_SDCP:
    {
      uint16_t answer = 0;
      return SdcpRequest(true, SDCP_PRESET, static_cast<uint16_t>(code), m_timeouts.modeMs, answer);
    }
    case Brand::EPSON:
    {
      std::string answer;
      Result result = EpsonCommand("CMODE " + Hex2(code), m_timeouts.modeMs, answer);
      if (result.Ok() && !answer.empty())
        return {Failure::PROTOCOL, Printable(answer)};
      return result;
    }
    case Brand::NONE:
      break;
  }
  return {Failure::NOT_AVAILABLE, "no projector chosen"};
}

Result CSession::SetAnamorphic(int value)
{
  if (value < 0 || value >= AnamorphicModesOf(m_brand))
    return {Failure::NOT_AVAILABLE,
            "no anamorphic mode " + std::to_string(value) + " with " + BrandName(m_brand)};
  // (JVC: INVS, "0" off and "1" to "4" A to D; the only protocol here that has it)
  return JvcOperation("INVS", std::to_string(value), m_timeouts.modeMs);
}

// ------------------------------------------------------------------------- what else a projector has

Result CSession::Settled(Result result)
{
  if (result.failure == Failure::NO_ANSWER || result.failure == Failure::PROTOCOL)
    Close();
  return result;
}

Result CSession::SetPower(bool on)
{
  if (m_brand == Brand::JVC)
    // (Hades: "0" stands by, "1" turns on; the state that it is in already is ignored. ProjectorCommands.h: [A] p. 11,
    // [B] p. 11, [C] p. 10, table 3-3, [D] p. 12)
    return Settled(JvcOperation("PW", on ? "1" : "0", m_timeouts.answerMs));
  if (m_brand == Brand::EPSON)
  {
    // (Hades: [E] pages 7 and 13. The projector answers once it has done it, 20 s to two minutes later: it took it
    // unless it says that it did not)
    std::string answer;
    Result result = EpsonCommand(on ? "PWR ON" : "PWR OFF", m_timeouts.answerMs, answer);
    if (result.failure == Failure::NO_ANSWER && m_buffer.empty())
      result = {};
    Close();
    return result;
  }
  return {Failure::NOT_AVAILABLE, std::string("no turning on or off with ") + BrandName(m_brand)};
}

Result CSession::SetItem(const Row& row, const std::string& value)
{
  if (m_brand == Brand::JVC)
    return Settled(JvcOperation(row.command, value, std::min(m_timeouts.modeMs, ITEM_MS)));
  if (m_brand == Brand::EPSON)
  {
    std::string answer;
    Result result =
        EpsonCommand(std::string(row.command) + " " + value, std::min(m_timeouts.modeMs, ITEM_MS), answer);
    if (result.Ok() && !answer.empty())
      result = {Failure::PROTOCOL, Printable(answer)};
    return Settled(result);
  }
  return {Failure::NOT_AVAILABLE, BrandName(m_brand)};
}

Result CSession::GetItem(const Row& row, std::string& value, int timeoutMs)
{
  value.clear();
  if (m_brand == Brand::JVC)
    return Settled(JvcReference(row.command, value, timeoutMs));
  if (m_brand == Brand::EPSON)
  {
    // (Hades: "LAMP?" is answered by "LAMP=120")
    const std::string head = std::string(row.command) + "=";
    std::string answer;
    Result result = EpsonCommand(std::string(row.command) + "?", timeoutMs, answer);
    if (result.Ok() && (answer.size() <= head.size() || answer.compare(0, head.size(), head) != 0))
      result = {Failure::PROTOCOL, Printable(answer)};
    if (result.Ok())
      value = answer.substr(head.size());
    return Settled(result);
  }
  return {Failure::NOT_AVAILABLE, BrandName(m_brand)};
}

Result CSession::MoveLens(LensMove move)
{
  if (m_brand != Brand::JVC)
    return {Failure::NOT_AVAILABLE, std::string("no moving of the lens with ") + BrandName(m_brand)};
  return Settled(JvcOperation(LENS_COMMANDS[static_cast<size_t>(move)], "", m_timeouts.modeMs));
}

} // namespace PROJECTOR
