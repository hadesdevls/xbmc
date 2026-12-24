/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <optional>

#include <gbm.h>
#include <xf86drmMode.h>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief The framebuffer of the kernel made of a buffer that goes to the screen, kept as the user
 *        data of its buffer of GBM (CDRMUtils::DrmFbGetFromBo())
 */
struct drm_fb
{
  struct gbm_bo* bo = nullptr;
  uint32_t fb_id;
  uint32_t format;
  uint32_t opaque_fb_id = 0;

  /*!
   * \brief Hades: what a framebuffer is made of where it is not the memory of its buffer of GBM:
   *        a dumb buffer of the driver (COwnScanout, Memory::DUMB; issue #33). NVIDIA's GBM
   *        imports no dumb buffer, and Kodi's queue holds buffers of GBM (IOwnBuffers): a small
   *        buffer of GBM stands for the dumb one there, and its user data is this framebuffer,
   *        made of the dumb buffer's handle. Nothing reads the small buffer: what the framebuffer
   *        is made of is asked here, never of it (CDRMUtils::FramePackedBufferUsable(),
   *        DescribeFramePackedBuffer(), DrmOpaqueFbGetFromBo()).
   */
  struct Own
  {
    uint32_t handle{0}; //!< of the dumb buffer, on the DRM file of the GBM device
    uint32_t width{0};
    uint32_t height{0};
    uint32_t pitch{0};
    uint64_t modifier{0};
  };
  std::optional<Own> own;

  //! Hades: its buffer goes while a plane may still show it, as its surface is made again while
  //! Kodi runs (KeepOnScreenWhenGone(), ReleaseFramebuffer())
  bool keepOnScreen = false;
};

/*!
 * \brief Hades: the framebuffer of a buffer of GBM stays on the screen when the buffer goes: it is
 *        closed then, not removed (ReleaseFramebuffer()). For the buffers of a surface that is made
 *        again while Kodi runs: EGL destroys every buffer of its surface with it, also the one that
 *        the screen shows (Mesa's dri2_drm_destroy_surface(), NVIDIA's egl-gbm FreeSurface()).
 *        Nothing for a buffer that has no framebuffer.
 */
inline void KeepOnScreenWhenGone(struct gbm_bo* bo)
{
  if (auto* fb = bo ? static_cast<drm_fb*>(gbm_bo_get_user_data(bo)) : nullptr)
    fb->keepOnScreen = true;
}

/*!
 * \brief Hades: a framebuffer whose buffer goes. Removed (drmModeRmFB()), the kernel turns off every
 *        plane that shows it, until a commit gives it another one (drm_framebuffer_remove(); where
 *        the driver cannot have its primary plane off, amdgpu, the CRTC goes off with it): the
 *        screen is black for that time. One that may be on the screen (keepOnScreen) is closed
 *        instead (DRM_IOCTL_MODE_CLOSEFB, Linux 6.8): its number goes, and the plane shows it until
 *        the next commit puts another one in its place, which frees it. Where the kernel has no
 *        such call, or refuses it, it is removed, as before.
 */
inline void ReleaseFramebuffer(int fd, uint32_t id, bool keepOnScreen)
{
  if (id == 0)
    return;
  if (keepOnScreen && drmModeCloseFB(fd, id) == 0)
    return;
  drmModeRmFB(fd, id);
}

//! \brief Hades: what the framebuffer of a buffer of GBM is made of, where that is not the buffer
//!        itself (drm_fb::own); nothing for any other buffer, or one that has no framebuffer yet
inline const drm_fb::Own* OwnFramebufferOf(struct gbm_bo* bo)
{
  const auto* fb = bo ? static_cast<const drm_fb*>(gbm_bo_get_user_data(bo)) : nullptr;
  return fb && fb->own ? &*fb->own : nullptr;
}

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
