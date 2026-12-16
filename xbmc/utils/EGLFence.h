/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "system_egl.h"

#include <chrono>
#include <vector>

#include <EGL/eglext.h>

namespace KODI
{
namespace UTILS
{
namespace EGL
{

class CEGLFence
{
public:
  explicit CEGLFence(EGLDisplay display);
  CEGLFence(CEGLFence const& other) = delete;
  CEGLFence& operator=(CEGLFence const& other) = delete;

  void CreateFence();
  void DestroyFence();
  bool IsSignaled();

#if defined(EGL_ANDROID_native_fence_sync) && defined(EGL_KHR_fence_sync)
  void CreateKMSFence(int fd);
  void CreateGPUFence();
  EGLint FlushFence();
  void WaitSyncGPU();
  void WaitSyncCPU();
  /*!
   * \brief Hades: wait for the KMS fence for a bounded time
   * \return false when it did not signal in that time: it is given up (the next frame brings
   *         the fence of its own commit), and destroyed once it has signalled; true when it
   *         signalled, when there was none, and when the wait failed (it is kept as one given up
   *         on then)
   */
  bool WaitSyncCPU(std::chrono::milliseconds timeout);
#endif

private:
  EGLDisplay m_display{nullptr};
  EGLSyncKHR m_fence{nullptr};

  PFNEGLCREATESYNCKHRPROC m_eglCreateSyncKHR{nullptr};
  PFNEGLDESTROYSYNCKHRPROC m_eglDestroySyncKHR{nullptr};
  PFNEGLGETSYNCATTRIBKHRPROC m_eglGetSyncAttribKHR{nullptr};

#if defined(EGL_ANDROID_native_fence_sync) && defined(EGL_KHR_fence_sync)
  EGLSyncKHR CreateFence(int fd);

  EGLSyncKHR m_gpuFence{EGL_NO_SYNC_KHR};
  EGLSyncKHR m_kmsFence{EGL_NO_SYNC_KHR};
  //! Hades: KMS fences that WaitSyncCPU() gave up on, destroyed once they have signalled
  std::vector<EGLSyncKHR> m_givenUpKmsFences;

  PFNEGLDUPNATIVEFENCEFDANDROIDPROC m_eglDupNativeFenceFDANDROID{nullptr};
  PFNEGLCLIENTWAITSYNCKHRPROC m_eglClientWaitSyncKHR{nullptr};
  PFNEGLWAITSYNCKHRPROC m_eglWaitSyncKHR{nullptr};
#endif
};

}
}
}
