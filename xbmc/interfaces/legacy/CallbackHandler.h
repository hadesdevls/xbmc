/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AddonClass.h"
#include "CallbackFunction.h"
#include "threads/Event.h"

#include <chrono>
#include <thread>

namespace XBMCAddon
{
  /**
   * This is the abstraction representing different ways to handle
   *  the execution of callbacks. Different language bindings may
   *  have different requirements.
   */
  class CallbackHandler : public AddonClass
  {
  protected:
    inline CallbackHandler() = default;

  public:
    virtual void invokeCallback(Callback* cb) = 0;
  };

  /**
   * This class is primarily for Python support (hence the "Retarded"
   *  prefix). Python (et. al. Retarded languages) require that
   *  the context within which a callback executes is under the control
   *  of the language. Therefore, this handler is used to queue
   *  messages over to a language controlled thread for eventual
   *  execution.
   *
   * The messages are queued per thread that executes them: queueKey()
   *  names the thread a handler's callbacks are for, and that thread
   *  runs them by calling makePendingCalls with the same key.
   *
   * @todo Allow a cross thread synchronous execution.
   * Fix the stupid means of calling the clearPendingCalls by passing
   *  userData which is specific to the handler/language type.
   */
  class RetardedAsyncCallbackHandler : public CallbackHandler
  {
  protected:
    inline RetardedAsyncCallbackHandler() = default;
  public:

    void invokeCallback(Callback* cb) override;
    static void makePendingCalls(const void* queueKey);
    static void clearPendingCalls(void* userData);

    /*!
     * \brief Drop every pending call and take no more, once scripts have stopped
     */
    static void clearAllPendingCalls();

    virtual bool isStateOk(AddonClass* obj) =  0;
    virtual bool shouldRemoveCallback(AddonClass* obj, void* userData) = 0;
    virtual const void* queueKey() const = 0;

  private:
    friend class CallbackWaiter;

    // Hades: the thread that made this handler, the one its callbacks run in (isStateOk() takes the
    // state of the thread that made it): a CallbackWaiter of it is woken by each of them
    const std::thread::id m_thread{std::this_thread::get_id()};
  };

  /**
   * Hades: a thread that waits for its callbacks to run them (xbmc.Monitor.waitForAbort(),
   * xbmc.sleep()). While it exists, each callback queued for a handler that this thread made sets
   * its event, so the thread runs it at once instead of waking 10 times a second to look for one.
   * The event is set when it is made if a callback for this thread is queued already: a wait with
   * it runs those first. Callbacks that come one after another run at most once in RUN_INTERVAL,
   * the 100 ms of before: after a run that a callback woke, the thread waits that long for nothing
   * but its end (or the abort), so a stream of them wakes it no more often than before.
   */
  class CallbackWaiter
  {
  public:
    CallbackWaiter();
    ~CallbackWaiter();
    CallbackWaiter(const CallbackWaiter&) = delete;
    CallbackWaiter& operator=(const CallbackWaiter&) = delete;

    static constexpr std::chrono::milliseconds RUN_INTERVAL{100};

    CEvent event;
    const std::thread::id thread{std::this_thread::get_id()};
  };

}
