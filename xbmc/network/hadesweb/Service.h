/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Channel.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <sys/types.h>

namespace HADESWEB
{

//! What the service needs of Kodi. All of it is called on the thread of the service, which waits for it: what takes
//! time or belongs to the application thread is handed on.
class IApplication
{
public:
  virtual ~IApplication() = default;

  virtual void Carry(uint64_t ticket, Level level, const Order& order) = 0;
  virtual void Ask(const Candidate& candidate) = 0;
  virtual void CandidateGone() = 0;
  //! The phones, as CPhones::Read() takes them
  virtual void Save(const std::string& phones) = 0;
  virtual int64_t Time() = 0;
  virtual int64_t Watching() = 0;
  //! Somebody listens: look at what there is to tell, and CService::Run() it to the channel, once for each call. Not
  //! called again before that.
  virtual void Look() = 0;
  virtual void Log(const std::string& line) = 0;
  //! The porter finds this one from now on: whoever answered the phones meanwhile is not needed (rescue/Rescue.cpp)
  virtual void AtTheDoor() {}
  virtual bool TakesFiles() { return true; }
};

/*!
 * \brief Hades: the thread that has the local socket of the porter and the channel (Channel.h)
 *
 * It exists only while the setting is on. With nobody there it sleeps without a timer; while a phone listens it looks at
 * what there is to tell a few times a second, never at each frame.
 */
class CService : private IHost
{
public:
  static constexpr int64_t LOOK_BUSY_MS = 200; //!< something changed or was asked for just now
  static constexpr int64_t LOOK_CALM_MS = 1000;
  static constexpr int64_t BUSY_FOR_MS = 5000;
  //! Look() with no answer for this long: what is behind does not move. The porter is let go of, so that the phones get
  //! to who can say so and start it again, until it moves. Longer than anything that Kodi does without drawing
  static constexpr int64_t STUCK_MS = 20 * 1000;
  static constexpr int64_t DOOR_AGAIN_MS = 5000; //!< a socket that could not be made is tried again

  explicit CService(IApplication& app) : m_app(app), m_channel(*this, m_phones) {}
  ~CService() override { Stop(); }

  struct Porter
  {
    std::string path; //!< of the socket, in a folder that exists already
    uid_t user{0}; //!< the only one that is listened to
    gid_t group{0}; //!< who may open the socket, with its owner
    int open{-1}; //!< the socket, that systemd made: it is neither made nor taken away here
    int64_t after{0}; //!< ms until it is made: nobody is answered before (Come())
  };

  //! phones: what was saved last (empty: nothing); byKey: as CPhones::Read(); secret: of the key that a phone may come
  //! with, as CChannel::OpenWindow(). Whoever waits already is heard after that. \return false: there is no socket;
  //! nothing was started
  bool Start(const Porter& porter,
             const std::string& phones,
             bool byKey = false,
             const std::optional<std::array<uint8_t, 16>>& secret = {});
  void Stop();
  bool Running() const { return m_thread.joinable(); }
  /*!
   * \brief Somebody at the TV wants a phone in, or out: without waiting for Porter::after
   *
   * IApplication::AtTheDoor() is called with the door open too, once what comes with it is saved: a Kodi that stood still
   * for a few seconds had the porter go to somebody else, who has the phones as they were.
   */
  void Come();

  //! Something for the channel to do, on its thread and in the order that it comes; from any thread
  void Run(std::function<void(CChannel&, int64_t now)> what);
  //! What Look() asked for: the same, and the next look may come
  void Looked(std::function<void(CChannel&, int64_t now)> what);

private:
  void Process();
  void Wake();
  void Close();
  void Accept();
  bool OpenDoor(std::string& why);
  void LeaveDoor();
  void LoseLine();
  bool ReadPackets(int64_t now);
  void WritePackets();
  void NextLook(int64_t now);

  // IHost
  void ToPorter(Bytes&& packet) override;
  void Carry(uint64_t ticket, Level level, const Order& order) override;
  void Ask(const Candidate& candidate) override { m_app.Ask(candidate); }
  void CandidateGone() override { m_app.CandidateGone(); }
  void PhonesChanged() override { m_save = true; }
  int64_t Time() override { return m_app.Time(); }
  int64_t Watching() override { return m_app.Watching(); }
  bool TakesFiles() override { return m_app.TakesFiles(); }

  static constexpr size_t MOST_WAITING = 2 * 1024 * 1024; //!< bytes that the porter does not take

  IApplication& m_app;
  CPhones m_phones;
  CChannel m_channel;
  Porter m_porter;
  std::thread m_thread;
  std::atomic<bool> m_stop{false};
  int m_listen{-1};
  int m_line{-1};
  int m_wake{-1};
  std::deque<Bytes> m_out;
  size_t m_outSize{0};
  bool m_save{false};
  bool m_looking{false};
  int64_t m_lookAt{0};
  int64_t m_lookedAt{0}; //!< when Look() was called last
  bool m_stuck{false};
  int64_t m_doorAt{0}; //!< when the socket is made, while there is none
  bool m_came{false}; //!< AtTheDoor() is to be called
  std::string m_noDoor; //!< why it could not be
  int64_t m_busyUntil{0};

  std::mutex m_mutex;
  std::vector<std::function<void(CChannel&, int64_t)>> m_todo;
};

} // namespace HADESWEB
