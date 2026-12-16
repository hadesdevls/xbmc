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
    /**
     * Hades: the waiter of a window that a script shows (xbmcgui.Window.doModal()): it sets wake
     * (the window's action event, which the window waits for) instead of its own event, and also
     * when Kodi closes (Closing()). After a callback has set it, the next ones do not until
     * Rearm(): see there.
     */
    explicit CallbackWaiter(CEvent& wake);
    ~CallbackWaiter();
    CallbackWaiter(const CallbackWaiter&) = delete;
    CallbackWaiter& operator=(const CallbackWaiter&) = delete;

    /**
     * Hades (a waiter made with wake), before each wait: true if a callback has set wake since the
     * last call, or one for this thread is still queued; then the caller waits RUN_INTERVAL, and
     * callbacks do not set wake until the next call, so that a stream of them wakes the thread no
     * more often than before (its other wakes, an action or the close, still come at once).
     * Otherwise false, and the next callback for this thread sets wake.
     */
    bool Rearm();

    /**
     * Hades: Kodi is closing (all scripts are told to abort): every waiter made with wake is woken,
     * and one made from now on is woken when made, so that a window sees that Kodi closes at once
     * instead of in up to 100 ms. The scripts are told when System.OnQuit reaches them, which can
     * be before Kodi sets m_bStop: from then on Rearm() returns true, so that a window looks for
     * that every RUN_INTERVAL, as before.
     */
    static void Closing();

    static constexpr std::chrono::milliseconds RUN_INTERVAL{100};

    CEvent event;
    const std::thread::id thread{std::this_thread::get_id()};

  private:
    friend class RetardedAsyncCallbackHandler;

    // whether a callback for a handler that thread made is queued (the lock of the queue held)
    static bool queuedFor(std::thread::id thread);

    // what a callback for this thread sets: event, or the wake of a window
    CEvent& m_target;
    const bool m_window = false;
    // (a window) whether a callback sets m_target now, and whether one has since the last Rearm()
    bool m_armed = true;
    bool m_woken = false;
  };

}
