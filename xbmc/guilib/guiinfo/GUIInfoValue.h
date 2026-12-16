/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <atomic>
#include <cassert>
#include <memory>

// Kept out of line: what a value does with its counted references (the atomic operations), and what
// the other threads run to read it. The functions that read a value keep the code they had for the
// thread that changes it, with a test of the thread, and add little for the compiler to inline in
// the files that use them.
#if defined(_MSC_VER) && !defined(__clang__)
#define GUIINFO_VALUE_OUT_OF_LINE __declspec(noinline)
#else
#define GUIINFO_VALUE_OUT_OF_LINE [[gnu::noinline]]
#endif

namespace KODI::GUILIB::GUIINFO
{
/*!
 * \brief The thread that changes the information the GUI shows of what plays: the playing item,
 * and what the info providers keep of it (their copy of the item, the slide shown, the streams).
 *
 * CGUIInfoManager::Initialize() marks the application's thread, which processes the application's
 * messages. Other threads (add-ons, JSON-RPC, jobs) read that information and ask the marked thread
 * for any change. Until a thread is marked (unit tests, for example), every thread reads the
 * published values and a change is made on the thread that asks for it.
 */
class CGUIInfoThread
{
public:
  //! Mark the calling thread as the one that changes the information
  static void Mark()
  {
    s_isCurrent = true;
    s_marked.store(true, std::memory_order_release);
  }

  //! Whether the calling thread is the one that changes the information
  static bool IsCurrent() { return s_isCurrent; }

  //! Whether the calling thread may change the information: it is the marked one, or none is
  static bool MayChange() { return s_isCurrent || !s_marked.load(std::memory_order_acquire); }

private:
  static inline thread_local constinit bool s_isCurrent{false};
  static inline constinit std::atomic_bool s_marked{false};
};

/*!
 * \brief A value of that information: changed by its thread (CGUIInfoThread), read by any.
 *
 * A value is never changed once set: a change sets a new one. The thread that changes it reads its
 * own reference without any synchronisation, as it is the only one that changes it. Any other
 * thread takes a counted reference from an atomic one, which keeps the value alive while it is
 * held, also after a new one is set.
 */
template<typename T>
class CGUIInfoValue
{
public:
  CGUIInfoValue() = default;
  explicit CGUIInfoValue(std::shared_ptr<const T> value)
    : m_own(value), m_published(std::move(value))
  {
  }

  CGUIInfoValue(const CGUIInfoValue&) = delete;
  CGUIInfoValue& operator=(const CGUIInfoValue&) = delete;

  //! Set a new value (on the thread that changes the information)
  GUIINFO_VALUE_OUT_OF_LINE void Set(std::shared_ptr<const T> value)
  {
    assert(CGUIInfoThread::MayChange());
    m_published.store(value, std::memory_order_release);
    m_own = std::move(value);
  }

  /*!
   * \brief Call a function with the value, for the calling thread: the thread that changes the
   * value reads its own, with nothing else to do; any other holds a counted reference for the call.
   * \param read called with the value, or nullptr if none is set. It keeps no pointer into the
   * value after it returns, and returns no reference into it.
   * \return what read returns
   */
  template<typename F>
  auto Read(F&& read) const
  {
    if (CGUIInfoThread::IsCurrent()) [[likely]]
      return read(m_own.get());
    return ReadPublished(read);
  }

  /*!
   * \brief The value, for the calling thread, where it is read in several places.
   * \param hold where a thread other than the one that changes the value keeps its reference while
   * it uses the value (that thread itself leaves it empty). A reference already kept there is used
   * again, so that the reads made with one hold see one value.
   * \return the value, or nullptr if none is set
   */
  const T* Get(std::shared_ptr<const T>& hold) const
  {
    if (CGUIInfoThread::IsCurrent())
      return m_own.get();
    return GetPublished(hold);
  }

private:
  //! A counted reference to the value set, for a thread other than the one that changes it
  class CHeld
  {
  public:
    GUIINFO_VALUE_OUT_OF_LINE explicit CHeld(const CGUIInfoValue& value)
      : m_value(value.m_published.load(std::memory_order_acquire))
    {
    }
    GUIINFO_VALUE_OUT_OF_LINE ~CHeld() {}

    CHeld(const CHeld&) = delete;
    CHeld& operator=(const CHeld&) = delete;

    const T* Get() const { return m_value.get(); }

  private:
    const std::shared_ptr<const T> m_value;
  };

  //! The part of Read() for the threads other than the one that changes the value
  template<typename F>
  GUIINFO_VALUE_OUT_OF_LINE auto ReadPublished(F& read) const
  {
    const CHeld held{*this};
    return read(held.Get());
  }

  //! The part of Get() for the threads other than the one that changes the value
  GUIINFO_VALUE_OUT_OF_LINE const T* GetPublished(std::shared_ptr<const T>& hold) const
  {
    if (!hold)
      hold = m_published.load(std::memory_order_acquire);
    return hold.get();
  }

  std::shared_ptr<const T> m_own;
  std::atomic<std::shared_ptr<const T>> m_published;
};
} // namespace KODI::GUILIB::GUIINFO

#undef GUIINFO_VALUE_OUT_OF_LINE
