/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GBMUtils.h"

#include "utils/log.h"

#include <algorithm>
#include <mutex>

using namespace KODI::WINDOWING::GBM;

namespace
{
std::once_flag flag;
}

bool CGBMUtils::CreateDevice(int fd)
{
  auto device = gbm_create_device(fd);
  if (!device)
  {
    CLog::Log(LOGERROR, "CGBMUtils::{} - failed to create device: {}", __FUNCTION__,
              strerror(errno));
    return false;
  }

  m_device.reset(new CGBMDevice(device));

  return true;
}

CGBMUtils::CGBMDevice::CGBMDevice(gbm_device* device) : m_device(device)
{
}

bool CGBMUtils::CGBMDevice::CreateSurface(
    int width, int height, uint32_t format, const uint64_t* modifiers, const int modifiers_count)
{
  gbm_surface* surface{nullptr};
#if defined(HAS_GBM_MODIFIERS)
  if (modifiers)
  {
    surface = gbm_surface_create_with_modifiers(m_device, width, height, format, modifiers,
                                                modifiers_count);
  }
#endif
  if (!surface)
  {
    surface = gbm_surface_create(m_device, width, height, format,
                                 GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
  }

  if (!surface)
  {
    CLog::Log(LOGERROR, "CGBMUtils::{} - failed to create surface: {}", __FUNCTION__,
              strerror(errno));
    return false;
  }

  CLog::Log(LOGDEBUG, "CGBMUtils::{} - created surface with size {}x{}", __FUNCTION__, width,
            height);

  m_surface.reset(new CGBMSurface(surface));

  return true;
}

CGBMUtils::CGBMDevice::CGBMSurface::CGBMSurface(gbm_surface* surface) : m_surface(surface)
{
}

CGBMUtils::CGBMDevice::CGBMSurface::~CGBMSurface()
{
  // Hades: the buffers of the window went with its EGL surface, destroyed before this one (Mesa's
  // dri2_drm_destroy_surface() and NVIDIA's egl-gbm destroy every buffer of their gbm_surface, also
  // those still locked): given back to it they would be used after they were freed. Those that stand
  // for the window's are given back to their own, here, while it may still be there.
  const auto abandon = [](const std::unique_ptr<CGBMSurfaceBuffer>& buffer)
  {
    if (buffer)
      buffer->Abandon();
  };
  std::ranges::for_each(m_buffers, abandon);
  abandon(m_scanoutBuffer);
  abandon(m_pendingBuffer);
  abandon(m_retiredBuffer);
  m_buffers.clear();
  m_scanoutBuffer.reset();
  m_pendingBuffer.reset();
  m_retiredBuffer.reset();
  m_own.reset();
  if (m_surface)
    gbm_surface_destroy(m_surface);
}

void CGBMUtils::CGBMDevice::CGBMSurface::ForEachWindowBuffer(
    const std::function<void(gbm_bo*)>& visit) const
{
  const auto window = [&visit](const std::unique_ptr<CGBMSurfaceBuffer>& buffer)
  {
    if (buffer && !buffer->Own() && buffer->Get())
      visit(buffer->Get());
  };
  std::ranges::for_each(m_buffers, window);
  window(m_scanoutBuffer);
  window(m_pendingBuffer);
  window(m_retiredBuffer);
}

std::unique_ptr<CGBMUtils::CGBMDevice::CGBMSurface::CGBMSurfaceBuffer> CGBMUtils::CGBMDevice::
    CGBMSurface::MakeBuffer() const
{
  if (m_own)
    return std::make_unique<CGBMSurfaceBuffer>(m_own);
  return std::make_unique<CGBMSurfaceBuffer>(m_surface);
}

CGBMUtils::CGBMDevice::CGBMSurface::CGBMSurfaceBuffer& CGBMUtils::CGBMDevice::CGBMSurface::
    LockFrontBuffer()
{
  m_buffers.emplace_back(MakeBuffer());
  if (m_buffers.back()->Own())
    ++m_ownQueued;

  if (!HasFreeBuffers())
  {
    m_mostHeld = std::max(m_mostHeld, m_buffers.size()); // (Hades: MostHeld())
    /*
     * We want to use call_once here because we want it to be logged the first time that
     * we have to release buffers. This means that the maximum amount of buffers had been reached.
     * For mesa this should be 4 buffers but it may vary across other implementations.
     */
    std::call_once(flag, [this]()
                   { CLog::Log(LOGDEBUG, "CGBMUtils - using {} buffers", m_buffers.size()); });

    // Hades: while the queue holds buffers of both kinds, the window's and those that stand for
    // them (IOwnBuffers), giving back one of the other kind frees none of the kind that is drawn
    // into: the oldest are given back until one is free, never the newest. They are older than the
    // one on the screen, whose flip came before this buffer is committed, as with one kind alone.
    // With buffers of one kind, one is given back, as before. (Of both kinds as the lock began: the
    // last one of the other kind given back does not end it, while none is free.)
    const bool mixed = m_own || m_ownQueued > 0;
    const auto giveBack = [this]
    {
      if (m_buffers.front()->Own())
        --m_ownQueued;
      m_buffers.pop_front();
    };
    giveBack();
    while (mixed && m_buffers.size() > 1 && !HasFreeBuffers())
      giveBack();
  }

  return *m_buffers.back();
}

void CGBMUtils::CGBMDevice::CGBMSurface::GiveBackRefused(gbm_bo* bo)
{
  if (!bo || m_buffers.empty() || m_buffers.back()->Get() != bo)
    return;
  if (m_buffers.back()->Own())
    --m_ownQueued;
  m_buffers.pop_back();
}

CGBMUtils::CGBMDevice::CGBMSurface::CGBMSurfaceBuffer::CGBMSurfaceBuffer(gbm_surface* surface)
  : m_surface(surface), m_buffer(gbm_surface_lock_front_buffer(surface))
{
}

CGBMUtils::CGBMDevice::CGBMSurface::CGBMSurfaceBuffer::CGBMSurfaceBuffer(
    const std::shared_ptr<IOwnBuffers>& own)
  : m_buffer(own ? own->LockFront() : nullptr), m_own(own), m_ownBuffer(true)
{
}

gbm_bo* CGBMUtils::CGBMDevice::CGBMSurface::LockTransactionalBuffer()
{
  if (m_pendingBuffer)
    return nullptr;
  auto buffer = MakeBuffer();
  if (!buffer->Get())
    return nullptr;
  m_pendingBuffer = std::move(buffer);
  return m_pendingBuffer->Get();
}

void CGBMUtils::CGBMDevice::CGBMSurface::CompleteTransactionalBuffer(bool presented, bool ahead)
{
  if (!m_pendingBuffer)
    return;
  if (presented)
  {
    // The blocking commit has replaced every legacy queued scanout buffer. (One that does not
    // wait never is the first of a transactional mode: the queue is empty by then.)
    m_buffers.clear();
    m_ownQueued = 0; // (Hades)
    // The buffer that the commit before this one retired left the screen with the flip of
    // that commit, which the caller has waited for; and with a blocking commit, the buffer
    // that was the scanout has left it too.
    m_retiredBuffer.reset();
    if (ahead)
      m_retiredBuffer = std::move(m_scanoutBuffer);
    m_scanoutBuffer = std::move(m_pendingBuffer);
  }
  else
    m_pendingBuffer.reset();
}

bool CGBMUtils::CGBMDevice::CGBMSurface::HasFreeBuffers() const
{
  // (Hades: of the buffers that are drawn into: those that stand for the window's, when there are)
  if (m_own)
    return m_own->HasFree();
  return static_cast<bool>(gbm_surface_has_free_buffers(m_surface));
}

void CGBMUtils::CGBMDevice::CGBMSurface::EndTransactionalMode()
{
  // Transfer the restored scanout to the ordinary queue without unlocking it.
  if (!m_pendingBuffer && m_scanoutBuffer)
  {
    if (m_scanoutBuffer->Own()) // (Hades)
      ++m_ownQueued;
    m_buffers.push_back(std::move(m_scanoutBuffer));
  }
}

CGBMUtils::CGBMDevice::CGBMSurface::CGBMSurfaceBuffer::~CGBMSurfaceBuffer()
{
  if (m_ownBuffer)
  {
    if (const auto own = m_own.lock(); own && m_buffer)
      own->Release(m_buffer);
    return;
  }
  if (m_surface && m_buffer)
    gbm_surface_release_buffer(m_surface, m_buffer);
}
