/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "EGLFence.h"

#include "EGLUtils.h"
#include "utils/log.h"

using namespace KODI::UTILS::EGL;

CEGLFence::CEGLFence(EGLDisplay display)
  : m_display(display),
    m_eglCreateSyncKHR(
        CEGLUtils::GetRequiredProcAddress<PFNEGLCREATESYNCKHRPROC>("eglCreateSyncKHR")),
    m_eglDestroySyncKHR(
        CEGLUtils::GetRequiredProcAddress<PFNEGLDESTROYSYNCKHRPROC>("eglDestroySyncKHR")),
    m_eglGetSyncAttribKHR(
        CEGLUtils::GetRequiredProcAddress<PFNEGLGETSYNCATTRIBKHRPROC>("eglGetSyncAttribKHR"))
{
#if defined(EGL_ANDROID_native_fence_sync) && defined(EGL_KHR_fence_sync)
  m_eglDupNativeFenceFDANDROID =
      CEGLUtils::GetRequiredProcAddress<PFNEGLDUPNATIVEFENCEFDANDROIDPROC>(
          "eglDupNativeFenceFDANDROID");
  m_eglClientWaitSyncKHR =
      CEGLUtils::GetRequiredProcAddress<PFNEGLCLIENTWAITSYNCKHRPROC>("eglClientWaitSyncKHR");
  m_eglWaitSyncKHR = CEGLUtils::GetRequiredProcAddress<PFNEGLWAITSYNCKHRPROC>("eglWaitSyncKHR");
#endif
}

void CEGLFence::CreateFence()
{
  m_fence = m_eglCreateSyncKHR(m_display, EGL_SYNC_FENCE_KHR, nullptr);
  if (m_fence == EGL_NO_SYNC_KHR)
  {
    CEGLUtils::Log(LOGERROR, "failed to create egl sync fence");
    throw std::runtime_error("failed to create egl sync fence");
  }
}

void CEGLFence::DestroyFence()
{
  if (m_fence == EGL_NO_SYNC_KHR)
  {
    return;
  }

  if (m_eglDestroySyncKHR(m_display, m_fence) != EGL_TRUE)
  {
    CEGLUtils::Log(LOGERROR, "failed to destroy egl sync fence");
  }

  m_fence = EGL_NO_SYNC_KHR;
}

bool CEGLFence::IsSignaled()
{
  // fence has been destroyed so return true immediately so buffer can be used
  if (m_fence == EGL_NO_SYNC_KHR)
  {
    return true;
  }

  EGLint status = EGL_UNSIGNALED_KHR;
  if (m_eglGetSyncAttribKHR(m_display, m_fence, EGL_SYNC_STATUS_KHR, &status) != EGL_TRUE)
  {
    CEGLUtils::Log(LOGERROR, "failed to query egl sync fence");
    return false;
  }

  if (status == EGL_SIGNALED_KHR)
  {
    return true;
  }

  return false;
}

#if defined(EGL_ANDROID_native_fence_sync) && defined(EGL_KHR_fence_sync)
EGLSyncKHR CEGLFence::CreateFence(int fd)
{
  CEGLAttributes<1> attributeList;
  attributeList.Add({{EGL_SYNC_NATIVE_FENCE_FD_ANDROID, fd}});

  EGLSyncKHR fence =
      m_eglCreateSyncKHR(m_display, EGL_SYNC_NATIVE_FENCE_ANDROID, attributeList.Get());

  if (fence == EGL_NO_SYNC_KHR)
  {
    CEGLUtils::Log(LOGERROR, "failed to create EGL sync object");
    return nullptr;
  }

  return fence;
}

void CEGLFence::CreateGPUFence()
{
  m_gpuFence = CreateFence(EGL_NO_NATIVE_FENCE_FD_ANDROID);
}

void CEGLFence::CreateKMSFence(int fd)
{
  m_kmsFence = CreateFence(fd);
}

EGLint CEGLFence::FlushFence()
{
  EGLint fd = m_eglDupNativeFenceFDANDROID(m_display, m_gpuFence);
  if (fd == EGL_NO_NATIVE_FENCE_FD_ANDROID)
    CEGLUtils::Log(LOGERROR, "failed to duplicate EGL fence fd");

  m_eglDestroySyncKHR(m_display, m_gpuFence);
  m_gpuFence = EGL_NO_SYNC_KHR;

  return fd;
}

void CEGLFence::WaitSyncGPU()
{
  if (!m_kmsFence)
    return;

  if (m_eglWaitSyncKHR(m_display, m_kmsFence, 0) != EGL_TRUE)
    CEGLUtils::Log(LOGERROR, "failed to create EGL sync point");
}

void CEGLFence::WaitSyncCPU()
{
  if (!m_kmsFence)
    return;

  if (m_eglClientWaitSyncKHR(m_display, m_kmsFence, 0, EGL_FOREVER_KHR) != EGL_FALSE)
  {
    m_eglDestroySyncKHR(m_display, m_kmsFence);
    // The handle is gone: a frame that brings no new fence must not wait on it and destroy it
    // again. By then it can be the handle of another sync object.
    m_kmsFence = EGL_NO_SYNC_KHR;
  }
}

bool CEGLFence::WaitSyncCPU(std::chrono::milliseconds timeout)
{
  // The ones given up before, once they have signalled (or, past eight, the oldest: EGL deletes a
  // sync object that a command still waits on only when that wait is over, EGL_KHR_wait_sync)
  std::erase_if(m_givenUpKmsFences,
                [this](EGLSyncKHR sync)
                {
                  EGLint status = EGL_UNSIGNALED_KHR;
                  if (m_eglGetSyncAttribKHR(m_display, sync, EGL_SYNC_STATUS_KHR, &status) ==
                          EGL_TRUE &&
                      status != EGL_SIGNALED_KHR)
                    return false;
                  m_eglDestroySyncKHR(m_display, sync);
                  return true;
                });
  if (m_givenUpKmsFences.size() > 8)
  {
    m_eglDestroySyncKHR(m_display, m_givenUpKmsFences.front());
    m_givenUpKmsFences.erase(m_givenUpKmsFences.begin());
  }

  if (!m_kmsFence)
    return true;

  const EGLint result =
      m_eglClientWaitSyncKHR(m_display, m_kmsFence, 0,
                             static_cast<EGLTimeKHR>(timeout.count()) * 1000000ULL);
  if (result == EGL_FALSE || result == EGL_TIMEOUT_EXPIRED_KHR)
  {
    // The GPU can still wait for it (WaitSyncGPU()): kept until it has signalled. The next frame
    // brings the fence of its own commit. (A wait that failed left it to the next frame, which
    // made a new one over it without destroying it.)
    m_givenUpKmsFences.push_back(m_kmsFence);
    m_kmsFence = EGL_NO_SYNC_KHR;
    return result == EGL_FALSE;
  }
  m_eglDestroySyncKHR(m_display, m_kmsFence);
  m_kmsFence = EGL_NO_SYNC_KHR;
  return true;
}
#endif
