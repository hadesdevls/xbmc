/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <atomic>

namespace KODI
{
namespace RENDERING
{

//! Hades: the framebuffer that stands for the window, which what Kodi draws for the display goes
//! into: 0 (the window of EGL) unless the window system draws into buffers that it allocates
//! itself (GBM: COwnScanout, output of more than 8 bits where EGL offers no window of them). Code
//! that binds the window again after drawing into a framebuffer of its own binds this one instead
//! of 0. Framebuffers are objects of the GL context of the render thread, where this is asked.
inline std::atomic<unsigned int> g_outputFramebuffer{0};

inline unsigned int OutputFramebuffer()
{
  return g_outputFramebuffer.load(std::memory_order_relaxed);
}

inline void SetOutputFramebuffer(unsigned int framebuffer)
{
  g_outputFramebuffer.store(framebuffer, std::memory_order_relaxed);
}

} // namespace RENDERING
} // namespace KODI
