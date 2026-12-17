/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "GBMUtils.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "system_egl.h"

#include <EGL/eglext.h>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Hades: which of a few buffers a frame is drawn into, and which are held for the screen,
 * as a gbm_surface does with its own (GBMUtils.h, IOwnBuffers): the buffer drawn last becomes the
 * front one when the frame is swapped; Kodi locks the front one for its commit and gives a locked
 * one back when it no longer holds it (two at most: the one on the screen and the one whose flip
 * comes next, CGBMSurface::LockFrontBuffer()); the next frame is drawn into one that is neither,
 * chosen only when it is needed (Back()), after Kodi has given back what it gives back.
 * No GL and no GBM: what the indices stand for is the caller's.
 */
class COwnBufferRing
{
public:
  explicit COwnBufferRing(unsigned int count) : m_buffers(count) {}

  unsigned int Count() const { return static_cast<unsigned int>(m_buffers.size()); }

  //! The buffer the next frame is drawn into: the one chosen before, or one that is neither held
  //! nor the front one; -1 when there is none
  int Back()
  {
    if (m_back >= 0)
      return m_back;
    for (unsigned int i = 0; i < m_buffers.size(); ++i)
    {
      const unsigned int index = (m_next + i) % m_buffers.size();
      if (Free(index))
      {
        m_back = static_cast<int>(index);
        m_next = (index + 1) % m_buffers.size();
        return m_back;
      }
    }
    return -1;
  }

  //! The frame drawn into the back buffer is done: it becomes the front one (a front one that was
  //! never locked is free again, as with eglSwapBuffers() twice). False when there was no back
  //! buffer.
  bool Swap()
  {
    if (m_back < 0)
      return false;
    m_front = m_back;
    m_back = -1;
    return true;
  }

  //! The front buffer, locked; when none was swapped since the last lock, the one locked last
  //! again; -1 when none was ever swapped
  int LockFront()
  {
    if (m_front >= 0)
    {
      m_lastLocked = m_front;
      m_front = -1;
    }
    if (m_lastLocked >= 0)
      ++m_buffers[m_lastLocked].locks;
    return m_lastLocked;
  }

  //! One lock of the buffer is given back
  void Release(int index)
  {
    if (index >= 0 && index < static_cast<int>(m_buffers.size()) && m_buffers[index].locks > 0)
      --m_buffers[index].locks;
  }

  //! A buffer is left to draw the next frame into (or was chosen for it already)
  bool HasFree() const
  {
    if (m_back >= 0)
      return true;
    for (unsigned int i = 0; i < m_buffers.size(); ++i)
      if (Free(i))
        return true;
    return false;
  }

  //! No buffer is locked
  bool Unlocked() const
  {
    for (const auto& buffer : m_buffers)
      if (buffer.locks > 0)
        return false;
    return true;
  }

  unsigned int Locks(unsigned int index) const { return m_buffers[index].locks; }
  int BackIndex() const { return m_back; }
  int FrontIndex() const { return m_front; }

private:
  bool Free(unsigned int index) const
  {
    return m_buffers[index].locks == 0 && static_cast<int>(index) != m_front &&
           static_cast<int>(index) != m_back;
  }

  struct Buffer
  {
    unsigned int locks{0};
  };
  std::vector<Buffer> m_buffers;
  int m_back{-1};
  int m_front{-1};
  int m_lastLocked{-1};
  unsigned int m_next{0};
};

/*!
 * \brief Hades: what describes a buffer to import into EGL (EGL_EXT_image_dma_buf_import)
 */
struct OwnDmaBuf
{
  uint32_t fourcc{0};
  int width{0};
  int height{0};
  int planes{0};
  int fd[4]{-1, -1, -1, -1};
  uint32_t offset[4]{};
  uint32_t pitch[4]{};
  uint64_t modifier{0};
  //! the modifier is said to EGL (EGL_EXT_image_dma_buf_import_modifiers); not for a buffer that
  //! was made without one (DRM_FORMAT_MOD_INVALID)
  bool hasModifier{false};
};

/*!
 * \brief Hades: buffers of more than 8 bits that Kodi allocates itself (GBM, for scanout and
 * rendering) and draws into through framebuffer objects, where the EGL of the driver offers no
 * window of more than 8 bits while the planes take such buffers (nvidia-drm with the 580 driver:
 * AB30, XB30 and AB4H planes, EGL windows of 8 bits). They stand for the buffers of the window
 * (IOwnBuffers): the frame is drawn into the framebuffer of the back buffer
 * (KODI::RENDERING::OutputFramebuffer()), "swapped" (Swap()), and Kodi's commit takes the front
 * buffer, as it takes one of the window's (CGBMSurface::LockFrontBuffer()).
 * GLES only. Made and destroyed on the render thread, with its GL context current.
 *
 * A framebuffer object holds the bottom row of the picture first, so a frame drawn into one of
 * these
 * buffers is upside down for the display. Where the plane can reflect it (rotation, reflect-y) it
 * does (CDRMUtils::SetReflectY()); where it cannot (the 580 driver of NVIDIA), the frame is drawn
 * into a framebuffer object of the same format that stands for the window, and the GPU flips it
 * into the buffer that goes to the screen when the frame is swapped (flipOnGpu: one blit of the
 * picture, which copies each value as it is).
 *
 * The same, of 8 bits, for an HDMI 3D frame-packed mode of nvidia-drm where the driver refuses the
 * window's buffer (FramePackedOwn.h): buffers of the format of the window, with their lines one
 * after another (linear), flipped by the GPU (the plane of such a mode takes no rotation).
 *
 * Where GBM cannot make those (NVIDIA's GBM refuses a linear buffer for scanout and rendering), they
 * are the driver's own dumb buffers (Memory::DUMB): nvidia-drm makes a dumb buffer pitch linear, for
 * scanout, in video memory on a card that has it (nvidia-drm-gem-nvkms-memory.c,
 * nv_drm_dumb_create()), which its display engine scans out. GBM takes no part in them: NVIDIA's
 * GBM refuses to import one ("Invalid argument", issue #33, RTX 5090 with 1.2.2). Each is made on
 * Kodi's DRM file, its framebuffer is made of its handle with DRM_FORMAT_MOD_LINEAR, and a small
 * buffer of GBM stands for it in Kodi's queue, which holds buffers of GBM: the user data of that
 * small buffer is the framebuffer (drm_fb::own, DRMFramebuffer.h), which CDRMUtils::DrmFbGetFromBo()
 * gives for it. The small buffer is never drawn into or shown. Each dumb buffer is mapped for the
 * processor. Where the EGL of the driver imports it (its dma-buf), the GPU flips each frame into it,
 * as into GBM's, and that the GPU writes where the display engine reads is checked through the
 * mapping before use (DumbLayoutProbe()); otherwise, or where that check fails, the frame drawn
 * into the framebuffer object of the frame is read back and copied by the processor into the
 * buffer, flipped, in each frame (CopiesOnCpu(): checked before use like the rest).
 */
class COwnScanout : public IOwnBuffers
{
public:
  //! Buffers, as many as Kodi holds of the window on nvidia-drm: one on the screen, one whose flip
  //! comes next, and one drawn into
  static constexpr unsigned int BUFFERS = 3;

  //! (Hades) What the buffers are made of
  enum class Memory
  {
    GBM, //!< gbm_bo_create*(), for scanout and rendering
    DUMB, //!< dumb buffers of the DRM driver, with framebuffers of their own (8 bits only)
  };

  ~COwnScanout() override;

  /*!
   * \brief Buffers of this format, each imported into EGL, bound to a framebuffer object, and
   * checked: the framebuffer is complete, and keeps values of more than 8 bits (Probe())
   * \param modifiers those the plane takes for the format (none: linear, or the driver's choice)
   * \param flipOnGpu the frames are drawn upright into a framebuffer object of their own and
   * flipped into the buffers by the GPU (Swap()), checked before use with the rest (FlipProbe())
   * \param linear (Hades) the lines of each buffer have to lie one after another: where GBM makes
   * them without modifiers it is told so (GBM_BO_USE_LINEAR); modifiers then holds
   * DRM_FORMAT_MOD_LINEAR alone
   * \param[out] failed which step failed, in plain words
   * \param memory (Hades) what the buffers are made of; Memory::DUMB needs \p drmFd, the DRM file
   * of \p device, flipOnGpu and a format of 8 bits, and is linear whatever \p linear says
   * \return nullptr when a step failed; nothing is left of what was made
   */
  static std::shared_ptr<COwnScanout> Create(gbm_device* device,
                                             EGLDisplay display,
                                             int width,
                                             int height,
                                             uint32_t format,
                                             const std::vector<uint64_t>& modifiers,
                                             bool flipOnGpu,
                                             bool linear,
                                             std::string& failed,
                                             Memory memory = Memory::GBM,
                                             int drmFd = -1);

  //! (Hades) Whether the bytes of a pixel of the format lie in memory as B, G, R, A (ARGB8888,
  //! XRGB8888: true) or as R, G, B, A (ABGR8888, XBGR8888: false); nothing for any other format
  static std::optional<bool> MemoryIsBgra(uint32_t format);
  /*!
   * \brief (Hades) The rows that glReadPixels() gives of a frame (its bottom row first, 4 bytes a
   * pixel, R, G, B, A or, where \p rowsBgra, B, G, R, A) written into a buffer of \p format (8 bits,
   * MemoryIsBgra()), its top row first, each row at \p pitch bytes from the one before
   * \return false where the format is not one of 8 bits or the pitch is too small (nothing written)
   */
  static bool CopyRowsFlipped(const uint8_t* rows,
                              int width,
                              int height,
                              bool rowsBgra,
                              uint32_t format,
                              uint8_t* target,
                              uint32_t pitch);
  /*!
   * \brief (Hades) Whether a row of a buffer of \p format (8 bits, MemoryIsBgra()) holds, in its
   *        first four pixels, the values of the probes (\p probe) or black: what the GPU's flip or
   *        the processor's copy of a probe frame leaves in its bottom row and in its top row
   * \param[out] failed which value was not, in plain words (\p where names the row)
   */
  static bool RowHolds(
      const uint8_t* row, uint32_t format, bool probe, const char* where, std::string& failed);

  //! The format is one these buffers can be made of (8-bit, 10-bit or half-float RGB)
  static bool Supported(uint32_t format);
  //! Bits of each component of the format (8, 10, or 16 for half floats; 0 when not Supported())
  static int Bits(uint32_t format);
  static bool IsFloat(uint32_t format);

  // Steps of Create(), on their own for the test of the host (and for nothing else)
  //! \brief An EGL image of the buffer that the descriptor names (the fds are not taken)
  static EGLImageKHR ImportDmaBuf(EGLDisplay display, const OwnDmaBuf& buffer, std::string& failed);
  //! \brief A renderbuffer of the image and a framebuffer object with it; complete, or nothing
  static bool MakeTarget(EGLImageKHR image, unsigned int& renderbuffer, unsigned int& framebuffer,
                         std::string& failed);
  //! \brief Four pixels of the framebuffer cleared to values that 8 bits cannot hold (of a
  //! buffer of \p bits 10 or 16; of 8 bits, to 8-bit values), read back: the same values, or the
  //! step that failed. The framebuffer is then cleared to black. The GL state that it touches is
  //! put back.
  static bool Probe(unsigned int framebuffer, int bits, std::string& failed);
  //! \brief The flip of the GPU: four pixels of the bottom row of \p frame, cleared to values that
  //! 8 bits cannot hold (8-bit values in buffers of \p bits 8), are blitted flipped into \p target
  //! (both width x height, of the same format) and read back from its top row, where they have
  //! to be the same values, with the bottom row of \p target still black (a copy that did not
  //! flip fails). \p target is then cleared to black. The GL state that it touches is put back.
  static bool FlipProbe(unsigned int frame,
                        unsigned int target,
                        int width,
                        int height,
                        int bits,
                        std::string& failed);
  //! \brief The whole of \p source blitted, flipped from top to bottom, into \p target (the
  //! scissor test is off for it, and put back)
  static void FlipBlit(unsigned int source, unsigned int target, int width, int height);

  // IOwnBuffers (the GBM surface of the window, CGBMSurface)
  gbm_bo* LockFront() override;
  void Release(gbm_bo* bo) override;
  bool HasFree() const override { return m_ring.HasFree(); }

  //! The frame drawn is done: its buffer is the front one. Its GPU work is flushed, or finished
  //! when \p finish (no fence of it goes to the commit).
  bool Swap(bool finish);
  //! The framebuffer of the buffer that the next frame is drawn into is bound, and is the one
  //! that stands for the window (OutputFramebuffer()); false when none is free (then nothing is
  //! bound)
  bool BindBack();
  //! The window's framebuffer (0) is bound again, and stands for the window again
  static void UnbindAll();
  //! The frames are flipped by the GPU (Create(): flipOnGpu)
  bool FlipsOnGpu() const { return m_frameFramebuffer != 0; }
  //! (Hades) What the buffers are made of
  Memory MemoryKind() const { return m_memory; }
  //! (Hades) The frames are copied into the buffers by the processor, not drawn into them by the
  //! GPU (dumb buffers that the EGL of the driver cannot draw into); CopyReason() says why
  bool CopiesOnCpu() const { return m_copy; }
  const std::string& CopyReason() const { return m_copyReason; }

  //! The first buffer, for the driver's test before anything is shown through these
  gbm_bo* FirstBuffer() const { return m_buffers.empty() ? nullptr : m_buffers.front().bo; }
  //! (Hades) each of the buffers, for the driver's test of each before anything is shown through
  //! them; nullptr past the last
  gbm_bo* BufferAt(unsigned int index) const
  {
    return index < m_buffers.size() ? m_buffers[index].bo : nullptr;
  }
  uint32_t Format() const { return m_format; }
  uint64_t Modifier() const { return m_modifier; }
  int OutputBits() const { return Bits(m_format); }
  bool Floating() const { return IsFloat(m_format); }
  //! No buffer is held by Kodi's queue any more
  bool Unlocked() const { return m_ring.Unlocked(); }

private:
  COwnScanout() : m_ring(BUFFERS) {}

  struct Buffer
  {
    //! (Hades: for Memory::DUMB, the small buffer of GBM that stands for the dumb one in Kodi's
    //! queue, whose user data is the framebuffer of the dumb one: drm_fb::own)
    gbm_bo* bo{nullptr};
    EGLImageKHR image{EGL_NO_IMAGE_KHR};
    unsigned int renderbuffer{0};
    unsigned int framebuffer{0};
    //! (Hades) Memory::DUMB: its handle on the DRM file, its pitch and its mapping
    uint32_t dumbHandle{0};
    uint32_t pitch{0};
    uint8_t* map{nullptr};
    size_t mapSize{0};
  };
  //! (Hades) The EGL images and framebuffers of the buffers, given back (the buffers stay)
  void ReleaseTargets();
  //! (Hades) The frame read back from its framebuffer object and copied into the buffer at index
  bool CopyOut(unsigned int index, std::string& failed);
  //! (Hades) The copy checked: four pixels of the bottom row of the frame come back from the
  //! bottom row of the first buffer (its last one in memory, the last line that the display
  //! shows), and its top row stays black; the buffer is black after
  bool CopyProbe(std::string& failed);
  //! (Hades) Memory::DUMB drawn by the GPU: for each buffer, four pixels of the bottom row of the
  //! frame, flipped by the GPU into it, are read by the processor through its mapping where the
  //! display engine reads them, at its pitch (its last row), and its first row is black; each
  //! buffer is black after
  bool DumbLayoutProbe(std::string& failed);
  Memory m_memory{Memory::GBM};
  int m_drmFd{-1}; //!< (Hades) Memory::DUMB: the DRM file that the dumb buffers are of
  bool m_copy{false};
  bool m_readBgra{false};
  std::string m_copyReason;
  std::vector<uint8_t> m_rows;
  uint64_t m_copies{0};
  double m_copyMs{0.0};
  double m_copyMaxMs{0.0};
  EGLDisplay m_display{EGL_NO_DISPLAY};
  int m_width{0};
  int m_height{0};
  //! flipOnGpu: where the frame is drawn, upright, before it is flipped into a buffer (Swap())
  unsigned int m_frameRenderbuffer{0};
  unsigned int m_frameFramebuffer{0};
  uint32_t m_format{0};
  uint64_t m_modifier{0};
  std::vector<Buffer> m_buffers;
  COwnBufferRing m_ring;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
