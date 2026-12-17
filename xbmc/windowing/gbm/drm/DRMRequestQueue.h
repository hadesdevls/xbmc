/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <optional>
#include <utility>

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

/*!
 * \brief Hades: the fences of the request that a refused test falls back to
 *
 * That request (the front of the queue) went out with the fences of its own commit, and named
 * them still: the commit that fell back to it, with the framebuffer of the frame, carried its
 * in-fence, a descriptor that was closed once that commit was made (CDRMAtomic::FinishRequest()),
 * whose number may name another file by now (the driver refuses the commit, or waits for a fence
 * of something else), and its out-fence, written where nothing takes it. Now the request carries
 * the fences of the frame, as the request of the frame would have: its in-fence on the output
 * plane, with its framebuffer, and the out-fence of its flip on the CRTC; without one (no
 * framebuffer, or none was made for it), no fence. A property that a request names twice goes
 * with the value it was added with last (drmModeAtomicCommit()).
 *
 * \param request the request that is committed again: request.Naming(name) are the objects of
 *        which it names a property
 * \param fences the in-fence of the frame and where the out-fence of its flip is written
 * \param add adds a property to the request: add(object, name, value)
 */
template<typename Request, typename Object, typename Add>
void FenceFallback(const Request& request,
                   Object* plane,
                   Object* crtc,
                   std::optional<std::pair<uint64_t, uint64_t>> fences,
                   Add add)
{
  for (Object* object : request.Naming("IN_FENCE_FD"))
  {
    if (!fences || object != plane)
      add(object, "IN_FENCE_FD", static_cast<uint64_t>(-1));
  }
  for (Object* object : request.Naming("OUT_FENCE_PTR"))
  {
    if (!fences || object != crtc)
      add(object, "OUT_FENCE_PTR", 0);
  }
  if (fences)
  {
    add(crtc, "OUT_FENCE_PTR", fences->second);
    add(plane, "IN_FENCE_FD", fences->first);
  }
}

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
