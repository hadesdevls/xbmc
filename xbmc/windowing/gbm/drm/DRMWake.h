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

/*
 * Hades: what to do with the output after the system woke from a suspend (CPowerManager::OnWake(),
 * CWinSystemGbm::OnSystemWake()).
 *
 * amdgpu and i915 save the state of their outputs on suspend and restore it on resume
 * (drm_mode_config_helper_suspend()/resume()): the output is on as before, and Kodi's commits go
 * on. nvidia-drm does not: NVKMS turns every head off to suspend, nvidia-drm resets the DRM state
 * (drm_mode_config_reset() in nv_drm_suspend_resume()), and its comment says that "the DRM client
 * (or fbdev helper functions) will restore the appropriate mode on resume", which assumes a VT
 * switch that Kodi on GBM does not make. Kodi went on with commits of its planes on a head that the
 * kernel has off: the kernel refuses them, and the screen stays black.
 *
 * The kernel's own state says which case it is: the ACTIVE property of the CRTC that Kodi drives,
 * read from the kernel after the wake. Pure: a test builds it on the host.
 */
namespace DRMWAKE
{
enum class Output
{
  OFF_BY_KODI, //!< Kodi had the output off (DPMS): it is left so
  UNKNOWN, //!< the kernel's state could not be read: nothing is done
  KEPT, //!< the kernel has the output on, as Kodi does: nothing to do (amdgpu, i915)
  SET_AGAIN, //!< the kernel has it off while Kodi had it on: the mode is set again (nvidia-drm)
};

//! \param kodiActive whether Kodi has the output on (CDRMAtomic::IsActive())
//! \param kernelActive the ACTIVE property of the CRTC as the kernel has it now
inline Output AfterWake(bool kodiActive, std::optional<uint64_t> kernelActive)
{
  if (!kodiActive)
    return Output::OFF_BY_KODI;
  if (!kernelActive.has_value())
    return Output::UNKNOWN;
  return *kernelActive != 0 ? Output::KEPT : Output::SET_AGAIN;
}
} // namespace DRMWAKE
