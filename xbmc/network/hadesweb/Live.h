/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Noise.h"
#include "Orders.h"

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace HADESWEB
{
/*!
 * \brief What the phones look at with Op::LIVE: the video analyser (WebPicture.cpp), or what a test has in its place. All
 *        of it is called by the thread of CLive
 */
class ILiveSource
{
public:
  //! What there is now, by its numbers: each one is more than the last, but for one that begins again; 0: nothing
  struct Now
  {
    uint64_t numbers{0};
    uint64_t picture{0}; //!< that of the numbers that its picture is of
  };
  struct Told
  {
    struct Part
    {
      std::string name;
      View bytes; //!< they are there until the next one is told
    };
    std::string said{"{}"}; //!< an object, in JSON
    std::vector<Part> parts;
  };
  enum class Plays
  {
    NOT_KNOWN, //!< yet
    NOTHING, //!< that has a picture
    VIDEO
  };

  virtual ~ILiveSource() = default;
  //! Somebody looks, after a while with nobody
  virtual void Begin() = 0;
  //! ... and still does: said twice a second
  virtual void Keep() = 0;
  //! ... at a picture of this size (LiveAsk)
  virtual void Want(int size) = 0;
  virtual Plays Is() = 0;
  //! \param picture somebody waits for one too
  virtual Now Take(bool picture) = 0;
  /*!
   * \param newer what was taken last goes in it, and else only what does not come with a picture (LiveAsk::LAST)
   * \param picture ... and its picture
   */
  virtual Told Tell(const LiveAsk& ask, bool newer, bool picture) = 0;
};

/*!
 * \brief Who gives the phones what the analyser sees while they look at it: its numbers and its picture, of the same moment
 *        and in one answer, as soon as there is something newer than what each one has. After HOLD_MS with nothing newer it
 *        says so, and the page asks again: a phone that went away is not waited for
 *
 * A thread of its own, that is there only while somebody looks: the picture is made into a JPEG in it, once for all the
 * phones that want it in that size. Neither the thread that draws the film nor that of the orders does it, or waits for it.
 * Who is slow asks for the next one later, and gets the newest that there is then: there is no queue.
 *
 * An answer is what is said, in JSON, after its size (4 bytes, little endian), and then the bytes that it names in "with":
 * [[name, size], ...]. "g" is the number to ask with the next time, and "held" for how many ms the phone waited here, which
 * tells it what the way took.
 */
class CLive
{
public:
  using Answer = std::function<void(Result, Bytes&&)>;
  static constexpr int64_t HOLD_MS = 500;

  explicit CLive(ILiveSource& source) : m_source(source) {}
  ~CLive() { Stop(); }

  //! Any thread
  void Ask(const LiveAsk& ask, Answer answer);
  //! Until somebody asks again. Not from an answer
  void Stop();

private:
  struct Phone
  {
    LiveAsk ask;
    Answer answer;
    int64_t since;
  };
  void Process();
  bool Give(const Phone& phone, const ILiveSource::Now& now, int64_t clock);

  ILiveSource& m_source;
  std::mutex m_lock;
  std::condition_variable m_wake;
  std::vector<Phone> m_came;
  std::thread m_thread;
  bool m_runs{false};
  bool m_stop{false};
};
} // namespace HADESWEB
