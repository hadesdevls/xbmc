/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Hades: where the vblanks of the output are, for the first picture of a scene of Dolby
 *        Vision sent as HDR10+ that waits for its own measurement until a margin before the next
 *        one (dvbridge_dvplus_wait_budget())
 *
 * The vblank ioctl tells the time of the last vblank where the driver has vblanks (amdgpu, i915);
 * nvidia-drm has none with its defaults. Every driver flips with the out-fence of its commit, and
 * that fence is signalled at the flip with the kernel's time of it (CLOCK_MONOTONIC, as the
 * vblank's): the flips of the output are on the grid of its vblanks. So: the vblank where it can
 * be read, else the last flip whose time was read, with the period of the mode it flipped in. A
 * flip anchors the grid again (every one: none drifts from it), and nothing is taken from a flip
 * after a flip that did not come or whose time could not be read, after a change of mode (or of
 * the period), or after a new video, until the next one comes.
 *
 * Only what is decided is here, with nothing of DRM in it, so that a test can run it.
 */
class CDVPlusClock
{
public:
  enum class Source
  {
    NONE, //!< nothing tells where the vblanks are: the picture does not wait
    VBLANK, //!< the vblank ioctl
    FLIP, //!< the last flip
  };

  //! A flip came at ns (the time of its out-fence), in a mode of this period (ns); 0 or less: its
  //! time could not be read, which is as a flip that did not come
  void Flipped(int64_t ns, int64_t period)
  {
    if (ns <= 0 || period <= 0)
    {
      Lost();
      return;
    }
    m_flip = ns;
    m_period = period;
  }

  //! A flip did not come, a change of mode, a new video: nothing of the flips before counts
  void Lost()
  {
    m_flip = 0;
    m_period = 0;
  }

  /*!
   * \brief The time of a vblank of the output to count the next one from (0: none), and from what
   * \param vblank the time of the last vblank that the ioctl gave (0: it gave none)
   * \param period the period of the mode now (ns)
   */
  int64_t Anchor(int64_t vblank, int64_t period, Source* source) const
  {
    if (vblank > 0 && period > 0)
    {
      *source = Source::VBLANK;
      return vblank;
    }
    if (m_flip > 0 && period > 0 && period == m_period)
    {
      *source = Source::FLIP;
      return m_flip;
    }
    *source = Source::NONE;
    return 0;
  }

private:
  int64_t m_flip = 0;
  int64_t m_period = 0;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
