/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>

namespace ActiveAE
{

/*!
 * \brief Hades: a flush that a stream asks of the engine (CActiveAE::FlushStream())
 *
 * A flush is done while its caller waits for it, or not at all. The caller waits for a second: an
 * engine that opens its output or lists the devices may take longer to get to it. A request that
 * the engine has not begun by then is taken back, and the caller asks again before it adds anything
 * (CActiveAEStream::AddData()). One that it has begun is waited for until it is done.
 */
class CFlushRequest
{
public:
  //! \brief Of the caller: a new request
  //! \return its number, which goes to the engine with it
  unsigned int Make()
  {
    std::unique_lock lock(m_lock);
    m_state = State::ASKED;
    return ++m_number;
  }

  //! \brief Of the engine, before it flushes
  //! \return false if it must not: the request was taken back
  bool Begin(unsigned int number)
  {
    std::unique_lock lock(m_lock);
    if (number != m_number || m_state != State::ASKED)
      return false;
    m_state = State::BEGUN;
    return true;
  }

  //! \brief Of the engine, once it has flushed
  void Finish()
  {
    {
      std::unique_lock lock(m_lock);
      m_state = State::DONE;
    }
    m_finished.notify_all();
  }

  //! \brief Of the caller, which waits no longer for the request to begin
  //! \return false if the engine has begun it, or done it
  bool TakeBack()
  {
    std::unique_lock lock(m_lock);
    if (m_state != State::ASKED)
      return false;
    m_state = State::NONE;
    return true;
  }

  //! \brief Of the caller: waits for a request that the engine has begun
  bool WaitFinished(std::chrono::milliseconds timeout)
  {
    std::unique_lock lock(m_lock);
    return m_finished.wait_for(lock, timeout, [this]() { return m_state != State::BEGUN; });
  }

private:
  enum class State
  {
    NONE,
    ASKED,
    BEGUN,
    DONE,
  };

  std::mutex m_lock;
  std::condition_variable m_finished;
  State m_state{State::NONE};
  unsigned int m_number{0};
};

} // namespace ActiveAE
