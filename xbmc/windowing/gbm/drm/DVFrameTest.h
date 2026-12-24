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
 * \brief Hades: whether a commit is tested (DRM_MODE_ATOMIC_TEST_ONLY) before it is made
 *
 * Every commit used to be tested first (CDRMAtomic::DrmAtomicCommit()). A commit of the ordinary
 * output needs it: when its test is refused, the request before it goes out instead, with the new
 * framebuffer. A commit of native Dolby Vision ("strict") does not fall back to anything: a refused
 * test and a refused commit are both a frame that is not shown, with the same error, and the same
 * reasons of the driver (the kernel backends write DVBRIDGE_REFUSED from their atomic check, which
 * the commit runs as the test does), and an atomic commit that fails changes nothing. A commit of
 * native output that changes nothing but the picture (a frame of the transport, or a picture kept
 * by a commit) is therefore committed without its test, which was a second check of each frame by
 * the driver for nothing: in nvidia-drm a validation by NVKMS. A modeset is still tested first.
 *
 * The first FRAMES_TESTED of them after each modeset of native output (its start, a change of mode)
 * are tested still, and the time of their tests is told (CDRMAtomic::TakeDVFrameIoctls()): what the
 * frames after them no longer spend is measured in the same video, on the GPU that plays it.
 *
 * This class only decides; a test builds it on the host.
 */
class CDVFrameTest
{
public:
  //! frames of native output tested after a modeset of it (ten seconds of film)
  static constexpr unsigned int FRAMES_TESTED = 240;

  //! A commit is about to be made: of native output or not (strict), allowing a modeset or not
  bool Tests(bool strict, bool modeset) const
  {
    return !strict || modeset || m_framesSinceModeset < FRAMES_TESTED;
  }

  //! ... and the driver took it
  void Accepted(bool strict, bool modeset)
  {
    if (!strict)
      return;
    if (modeset)
      m_framesSinceModeset = 0;
    else if (m_framesSinceModeset < FRAMES_TESTED)
      ++m_framesSinceModeset;
  }

private:
  unsigned int m_framesSinceModeset = 0;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
