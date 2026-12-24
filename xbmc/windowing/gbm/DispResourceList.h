/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/DispResource.h"
#include "threads/CriticalSection.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <vector>

namespace KODI::WINDOWING::GBM
{

/*!
 * \brief The resources of the display (IDispResource), and whether the display is lost now.
 *
 * Each resource is told of a loss of the display and of its end in pairs, never of a loss twice in
 * a row. One that registers while the display is lost is told of the loss as it registers, and of
 * its end with the others. Kodi makes a new CVideoPlayer for each video played from the interface:
 * one made while the change of mode after the video before was still on was told of neither, and
 * played with the display and the audio engine away (the start of its sound was lost).
 *
 * The flag is the window system's, which also reads it to know that a change of mode is on. Here it
 * is set and read under the section of the resources, so that a resource that registers is told of
 * the state that it finds and of every change after it.
 *
 * A loss is told to the last one registered first, and its end to the first one registered first.
 * The audio engine registers as Kodi starts and a player as it opens a video, after it. The engine
 * answers a loss on its own thread, and the thread that changes the mode waits for that answer;
 * while the engine lists its outputs (the ELD that a change of mode changes: about 550 ms on an RTX
 * 5090 with an AVR), a player told after it went on with its clock running, and the pictures that
 * came due meanwhile were late when the display came back: one was skipped, 0.7 s after the first
 * picture of a 3D video was shown (issue #33). Told first, the player pauses its clock before
 * anything waits, and resumes it after the engine is told that the display is back.
 */
class CDispResourceList
{
public:
  explicit CDispResourceList(std::atomic<bool>& lost) : m_lost(lost) {}

  void Register(IDispResource* resource)
  {
    std::unique_lock lock(m_section);
    m_resources.push_back(resource);
    if (m_lost)
      resource->OnLostDisplay();
  }

  void Unregister(IDispResource* resource)
  {
    std::unique_lock lock(m_section);
    const auto it = std::find(m_resources.begin(), m_resources.end(), resource);
    if (it != m_resources.end())
      m_resources.erase(it);
  }

  //! The display is lost: false, and nobody is told, if it was lost already
  bool TellLost()
  {
    std::unique_lock lock(m_section);
    if (m_lost.exchange(true))
      return false;
    Tell(&IDispResource::OnLostDisplay, true);
    return true;
  }

  //! The display is back
  void TellReset()
  {
    std::unique_lock lock(m_section);
    m_lost = false;
    Tell(&IDispResource::OnResetDisplay);
  }

private:
  //! lastFirst: the last one registered is told first (a loss)
  void Tell(void (IDispResource::*what)(), bool lastFirst = false)
  {
    // (one that a call before it unregistered is not told)
    std::vector<IDispResource*> resources = m_resources;
    if (lastFirst)
      std::reverse(resources.begin(), resources.end());
    for (IDispResource* resource : resources)
    {
      if (std::find(m_resources.begin(), m_resources.end(), resource) != m_resources.end())
        (resource->*what)();
    }
  }

  std::atomic<bool>& m_lost;
  CCriticalSection m_section;
  std::vector<IDispResource*> m_resources;
};

} // namespace KODI::WINDOWING::GBM
