/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Hades: what the queue of atomic requests of CDRMAtomic keeps once a commit is made
 *
 * The front of the queue is the last request that the driver took: a commit whose test the driver
 * refuses falls back to it, with the framebuffer of the frame. The back is the request that is
 * being filled. A commit is made of the back or, when its test was refused, of the front.
 *  - Taken: the request that went out is the one to fall back to from then on. When it was the
 *    back, the front before it goes. When it was the front (a fallback), the refused back goes:
 *    Kodi took the front out there too, and the request that the driver had refused became the
 *    one that every later refusal fell back to, and with it the frame was lost.
 *  - Not taken: the back goes, the refused request or the one whose commit failed.
 * The caller then puts a new empty request at the back.
 *
 * This function only decides; Queue is a deque of owning pointers to requests.
 */
template<typename Queue, typename Request>
void FinishAtomicRequest(Queue& queue, const Request* committed, bool taken)
{
  if (taken)
  {
    if (queue.size() > 1)
    {
      if (committed == queue.front().get())
        queue.pop_back();
      else
        queue.pop_front();
    }
  }
  else if (!queue.empty())
    queue.pop_back();
}

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
