/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Service.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <utility>

#include <poll.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace HADESWEB
{
namespace
{
int64_t Now()
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

int Listen(const CService::Porter& porter, std::string& why)
{
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  if (porter.path.size() >= sizeof(address.sun_path))
  {
    why = "the path is too long";
    return -1;
  }
  std::memcpy(address.sun_path, porter.path.c_str(), porter.path.size() + 1);
  const int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (fd < 0)
  {
    why = std::strerror(errno);
    return -1;
  }
  // (a socket that a Kodi that crashed left; anything else is not touched, and bind() then fails)
  struct stat there{};
  if (lstat(porter.path.c_str(), &there) == 0 && S_ISSOCK(there.st_mode))
    unlink(porter.path.c_str());
  if (bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
      chown(porter.path.c_str(), static_cast<uid_t>(-1), porter.group) != 0 ||
      chmod(porter.path.c_str(), 0660) != 0 || listen(fd, 4) != 0)
  {
    why = std::strerror(errno);
    close(fd);
    return -1;
  }
  return fd;
}
} // namespace

bool CService::Start(const Porter& porter,
                     const std::string& phones,
                     bool byKey,
                     const std::optional<std::array<uint8_t, 16>>& secret)
{
  Stop();
  // (what was saved is what counts: where there is nothing, nobody is in, whoever was before)
  m_phones = CPhones();
  if (!phones.empty() && !m_phones.Read(phones, byKey))
    m_app.Log("the phones that were let in could not be read: none is, and each one can be let in again");
  std::string why;
  m_porter = porter;
  m_stuck = false;
  m_doorAt = Now() + porter.after;
  m_wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (m_wake < 0 || (porter.after <= 0 && !OpenDoor(why)))
  {
    m_app.Log("no local socket for the page for a phone: " + (why.empty() ? std::strerror(errno) : why));
    Close();
    return false;
  }
  m_stop = false;
  if (secret)
    m_channel.OpenWindow(*secret);
  m_thread = std::thread(&CService::Process, this);
  return true;
}

void CService::Stop()
{
  if (!m_thread.joinable())
    return;
  m_stop = true;
  Wake();
  m_thread.join();
  LeaveDoor();
  Close();
  const std::lock_guard lock(m_mutex);
  m_todo.clear();
}

/*!
 * \brief The socket that the porter looks for
 */
bool CService::OpenDoor(std::string& why)
{
  m_listen = m_porter.open >= 0 ? m_porter.open : Listen(m_porter, why);
  return m_listen >= 0;
}

//! ... not there any longer: the porter that comes next looks for somebody else
void CService::LeaveDoor()
{
  if (m_listen < 0 || m_porter.open >= 0)
    return;
  unlink(m_porter.path.c_str());
  close(m_listen);
  m_listen = -1;
}

void CService::LoseLine()
{
  close(m_line);
  m_line = -1;
  m_out.clear();
  m_outSize = 0;
  m_channel.PorterGone();
}

void CService::Come()
{
  Run(
      [this](CChannel&, int64_t now)
      {
        m_doorAt = std::min(m_doorAt, now);
        m_came = true;
      });
}

void CService::Close()
{
  // (Run() may be called meanwhile)
  const std::lock_guard lock(m_mutex);
  for (int* fd : {&m_line, &m_listen, &m_wake})
  {
    if (*fd >= 0)
      close(*fd);
    *fd = -1;
  }
  m_out.clear();
  m_outSize = 0;
  m_looking = false;
}

void CService::Wake()
{
  const uint64_t one = 1;
  [[maybe_unused]] const ssize_t written = write(m_wake, &one, sizeof(one));
}

void CService::Run(std::function<void(CChannel&, int64_t)> what)
{
  const std::lock_guard lock(m_mutex);
  if (m_wake < 0 || m_stop)
    return;
  m_todo.push_back(std::move(what));
  Wake();
}

void CService::Looked(std::function<void(CChannel&, int64_t)> what)
{
  Run(
      [this, what = std::move(what)](CChannel& channel, int64_t now)
      {
        m_looking = false;
        if (std::exchange(m_stuck, false))
          m_doorAt = now;
        what(channel, now);
        channel.Flush(now);
      });
}

void CService::Carry(uint64_t ticket, Level level, const Order& order)
{
  // (what an order changes is seen at once; what only looks changes nothing, and a page that is open looks all the time)
  if (!OnlyLooks(order.op))
  {
    m_busyUntil = Now() + BUSY_FOR_MS;
    m_lookAt = std::min(m_lookAt, Now() + LOOK_BUSY_MS / 2);
  }
  m_app.Carry(ticket, level, order);
}

void CService::Accept()
{
  const int fd = accept4(m_listen, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
  if (fd < 0)
    return;
  ucred who{};
  socklen_t size = sizeof(who);
  if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &who, &size) != 0 || who.uid != m_porter.user)
  {
    m_app.Log("somebody that is not the porter opened its socket: refused");
    close(fd);
    return;
  }
  // the porter began again: the one before is gone, whatever its socket says
  if (m_line >= 0)
  {
    close(m_line);
    m_channel.PorterGone();
  }
  m_line = fd;
  m_out.clear();
  m_outSize = 0;
}

void CService::ToPorter(Bytes&& packet)
{
  if (m_line < 0)
    return;
  m_outSize += packet.size();
  m_out.push_back(std::move(packet));
}

void CService::WritePackets()
{
  while (m_line >= 0 && !m_out.empty())
  {
    const ssize_t sent = send(m_line, m_out.front().data(), m_out.front().size(), MSG_NOSIGNAL | MSG_DONTWAIT);
    if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR || errno == ENOBUFS) &&
        m_outSize <= MOST_WAITING)
      return;
    if (sent < 0)
      return LoseLine();
    m_outSize -= m_out.front().size();
    m_out.pop_front();
  }
}

//! \return false: the porter went away
bool CService::ReadPackets(int64_t now)
{
  std::vector<uint8_t> packet(CChannel::MOST_PACKET + 6);
  // (a few at a time: who writes a lot does not keep the rest waiting)
  for (int i = 0; i < 16; ++i)
  {
    const ssize_t size = recv(m_line, packet.data(), packet.size(), MSG_DONTWAIT);
    if (size < 0)
      return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
    if (size == 0)
      return false;
    m_channel.FromPorter(View(packet.data(), static_cast<size_t>(size)), now);
  }
  return true;
}

//! Asks for what there is to tell, where somebody listens and it is time
void CService::NextLook(int64_t now)
{
  if (!m_channel.Listened() || m_looking || now < m_lookAt)
    return;
  m_looking = true;
  m_lookedAt = now;
  m_lookAt = now + (now < m_busyUntil ? LOOK_BUSY_MS : LOOK_CALM_MS);
  m_app.Look();
}

void CService::Process()
{
  pthread_setname_np(pthread_self(), "HadesWeb");
  bool listened = false;
  m_came = true;
  while (!m_stop)
  {
    int64_t now = Now();
    if (m_listen < 0 && !m_stuck && now >= m_doorAt)
    {
      std::string why;
      if (OpenDoor(why))
        m_came = true;
      else
      {
        // (said once: it is tried again until there is one)
        if (why != m_noDoor)
          m_app.Log("no local socket for the page for a phone: " + why);
        m_noDoor = why;
        m_doorAt = now + DOOR_AGAIN_MS;
      }
    }
    if (m_looking && !m_stuck && m_porter.open < 0 && now - m_lookedAt >= STUCK_MS)
    {
      m_app.Log("Kodi does not move: the phones are left to who can start it again");
      m_stuck = true;
      WritePackets();
      if (m_line >= 0)
        LoseLine();
      LeaveDoor();
    }
    m_channel.Tick(now);
    if (m_channel.Listened() && !listened)
      m_busyUntil = now + BUSY_FOR_MS;
    listened = m_channel.Listened();
    NextLook(now);
    if (m_save)
    {
      m_save = false;
      m_app.Save(m_phones.Text());
    }
    if (m_came && m_listen >= 0)
    {
      m_came = false;
      m_app.AtTheDoor();
    }
    WritePackets();

    std::optional<int64_t> wait = m_channel.NextTick(now);
    if (listened && !m_looking)
      wait = std::min(wait.value_or(LOOK_CALM_MS), std::max<int64_t>(0, m_lookAt - now));
    if (m_looking && !m_stuck && m_porter.open < 0)
      wait = std::min(wait.value_or(STUCK_MS), std::max<int64_t>(0, m_lookedAt + STUCK_MS - now));
    if (m_listen < 0 && !m_stuck)
      wait = std::min(wait.value_or(INT64_MAX), std::max<int64_t>(0, m_doorAt - now));
    pollfd fds[3] = {{m_wake, POLLIN, 0},
                     {m_listen, POLLIN, 0},
                     {m_line, static_cast<short>(m_out.empty() ? POLLIN : POLLIN | POLLOUT), 0}};
    // (one more ms, so that the time that it waits for has come)
    if (poll(fds, m_line >= 0 ? 3 : 2, wait ? static_cast<int>(std::min<int64_t>(*wait + 1, 60 * 1000)) : -1) < 0 &&
        errno != EINTR)
    {
      m_app.Log(std::string("the local socket of the page for a phone cannot be waited for: ") + std::strerror(errno));
      break;
    }
    now = Now();
    if (fds[0].revents)
    {
      uint64_t count = 0;
      [[maybe_unused]] const ssize_t got = read(m_wake, &count, sizeof(count));
    }
    std::vector<std::function<void(CChannel&, int64_t)>> todo;
    {
      const std::lock_guard lock(m_mutex);
      todo.swap(m_todo);
    }
    for (const auto& what : todo)
      what(m_channel, now);
    if (m_line >= 0 && fds[2].revents && !ReadPackets(now))
      LoseLine();
    if (fds[1].revents)
      Accept();
  }
  m_channel.CloseWindow();
  if (m_save)
    m_app.Save(m_phones.Text());
  m_save = false;
  WritePackets();
  // (turned on again it has another porter, whose exchanges have the numbers of these)
  m_channel.End();
}

} // namespace HADESWEB
