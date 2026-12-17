/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Monitor.h"

#include "threads/SystemClock.h"

#include <algorithm>
#include <math.h>

using namespace std::chrono_literals;

namespace XBMCAddon
{
  namespace xbmc
  {
    Monitor::Monitor(): abortEvent(true)
    {
      XBMC_TRACE;
      if (languageHook)
      {
        Id = languageHook->GetAddonId();
        invokerId = languageHook->GetInvokerId();
        languageHook->RegisterMonitorCallback(this);
      }
    }

    void Monitor::AbortNotify()
    {
      XBMC_TRACE;
      abortEvent.Set();
    }

    bool Monitor::waitForAbort(double timeout)
    {
      XBMC_TRACE;
      int timeoutMS = ceil(timeout * 1000);
      XbmcThreads::EndTime<> endTime{std::chrono::milliseconds(timeoutMS)};

      if (timeoutMS <= 0)
        endTime.SetInfinite();

      // Hades: woken by the abort and by each callback queued for this thread, not every 100 ms to
      // look for one: a script that waits here no longer wakes 10 times a second for nothing
      // (and the callbacks that come one after another, at most every 100 ms, as before)
      CallbackWaiter callbacks;
      bool woken = false;
      while (!endTime.IsTimePast())
      {
        bool aborted;
        {
          DelayedCallGuard dg(languageHook);
          if (woken)
          {
            aborted =
                abortEvent.Wait(std::min(endTime.GetTimeLeft(), CallbackWaiter::RUN_INTERVAL));
            woken = false;
          }
          else
          {
            XbmcThreads::CEventGroup events{&abortEvent, &callbacks.event};
            CEvent* event;
            if (timeoutMS <= 0)
              event = events.wait();
            else // (an hour at most at a time: a wait cannot be given the longest durations)
              event = events.wait(std::min(endTime.GetTimeLeft(), std::chrono::milliseconds{1h}));
            aborted = abortEvent.Signaled();
            woken = event == &callbacks.event;
          }
        }
        // run callbacks queued before the abort first
        if (languageHook)
          languageHook->MakePendingCalls();
        if (aborted)
          return true;
      }
      return false;
    }

    bool Monitor::abortRequested()
    {
      XBMC_TRACE;
      return abortEvent.Signaled();
    }

    Monitor::~Monitor()
    {
      XBMC_TRACE;
      deallocating();
      DelayedCallGuard dg(languageHook);
      // we're shutting down so unregister me.
      if (languageHook)
      {
        DelayedCallGuard dc;
        languageHook->UnregisterMonitorCallback(this);
      }
    }
  }
}

