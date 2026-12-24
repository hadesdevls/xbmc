/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVPathChoice.h"
#include "DVStepDown.h"

#include <atomic>
#include <cstdint>

namespace KODI::WINDOWING::GBM
{

/*!
 * \brief Hades (3.0): a film of native Dolby Vision made smaller to go into the shape of the user's screen
 *        (windowing/ScreenShape.h: NativeFit::SMALLER), while the GPU keeps up with it there
 *
 * It goes out converted, which is more work than sending it as it comes. Its frames are a load of their own
 * (CDVFrameLoad::Smaller()), timed by the fidelity step-down (CDVStepDown) like any other, so what is found of them never
 * lowers the fidelity of the frames that go out as they come. Their ladder has two rungs: the film in the shape, and the film
 * where it comes. So where they do not keep up nothing of the picture is given up, neither its enhancement layer nor its
 * cadence: it goes back to its place until the video ends, and the videos of that kind that come after it, also in another
 * session with this GPU, driver and build, stay there from the start. The user has it tried again by turning the setting off
 * and on.
 *
 * The render thread calls it; NotSmooth() is read from any thread.
 */
class CNativeFit
{
public:
  /*!
   * \brief A frame is about to be drawn
   * \param asked the user has such a film made smaller
   * \param video the count of the video that it is of
   * \param smaller it is drawn so
   * \param load its load, as it comes (0: not known)
   * \param steps what is known of the loads
   * \return its load, drawn as it is
   */
  uint64_t Frame(bool asked, unsigned int video, bool smaller, uint64_t load, CDVStepDown& steps)
  {
    const uint64_t own = CDVFrameLoad::Smaller(load);
    if (!m_started || video != m_video)
      m_notSmooth = steps.Level(own) > 0;
    else if (asked && !m_asked)
    {
      steps.Forget(own);
      m_notSmooth = false;
    }
    else if (smaller && steps.Level(own) > 0)
      m_notSmooth = true; // (a scene with another area, of a kind known not to keep up)
    m_started = true;
    m_video = video;
    m_asked = asked;
    return smaller ? own : load;
  }

  /*!
   * \brief What was found of the frames of a load
   * \return whether the film goes back to its place for it
   */
  bool Found(uint64_t load, CDVStepDown::Why why)
  {
    using Why = CDVStepDown::Why;
    if (!CDVFrameLoad::IsSmaller(load) || (why != Why::BEHIND && why != Why::NO_GAIN && why != Why::NOTHING_KEEPS_UP))
      return false;
    m_notSmooth = true;
    return true;
  }

  //! The levels that change anything for the frames of a load: those of the renderer, and of a film made smaller, its two rungs
  static unsigned int Ladder(uint64_t load, unsigned int ladder) { return CDVFrameLoad::IsSmaller(load) ? 3u : ladder; }

  //! Native output ended
  void Ended() { m_started = m_asked = false; }

  //! Made smaller, the film of the video that plays did not play smoothly
  bool NotSmooth() const { return m_notSmooth.load(std::memory_order_relaxed); }

private:
  std::atomic<bool> m_notSmooth{false};
  bool m_started = false;
  bool m_asked = false;
  unsigned int m_video = 0;
};

} // namespace KODI::WINDOWING::GBM
