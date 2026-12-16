/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <deque>
#include <functional>
#include <memory>

#include <gbm.h>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/**
 * @brief Hades: buffers that stand for those of the window's gbm_surface, with its semantics: the
 * buffer drawn last is locked for scanout, a locked buffer is given back when Kodi no longer holds
 * it, and a new frame is drawn into a buffer that is neither (COwnScanout)
 */
class IOwnBuffers
{
public:
  virtual ~IOwnBuffers() = default;
  //! The buffer drawn last, locked; the one locked last again when none was drawn since (a flip
  //! to the same buffer); nullptr when none was ever drawn
  virtual gbm_bo* LockFront() = 0;
  //! A buffer that LockFront() gave is not held by Kodi any more (once for each time it gave it)
  virtual void Release(gbm_bo* bo) = 0;
  //! A buffer is left to draw the next frame into
  virtual bool HasFree() const = 0;
};

/**
 * @brief A wrapper for gbm c classes to allow OOP and RAII.
 *
 */
class CGBMUtils
{
public:
  CGBMUtils(const CGBMUtils&) = delete;
  CGBMUtils& operator=(const CGBMUtils&) = delete;
  CGBMUtils() = default;
  ~CGBMUtils() = default;

  /**
   * @brief Create a gbm device for allocating buffers
   *
   * @param fd The file descriptor for a backend device
   * @return true The device creation succeeded
   * @return false The device creation failed
   */
  bool CreateDevice(int fd);

  /**
   * @brief A wrapper for gbm_device to allow OOP and RAII
   *
   */
  class CGBMDevice
  {
  public:
    CGBMDevice(const CGBMDevice&) = delete;
    CGBMDevice& operator=(const CGBMDevice&) = delete;
    explicit CGBMDevice(gbm_device* device);
    ~CGBMDevice() = default;

    /**
     * @brief Create a gbm surface
     *
     * @param width The width to use for the surface
     * @param height The height to use for the surface
     * @param format The format to use for the surface
     * @param modifiers The modifiers to use for the surface
     * @param modifiers_count The amount of modifiers in the modifiers param
     * @return true The surface creation succeeded
     * @return false The surface creation failed
     */
    bool CreateSurface(int width,
                       int height,
                       uint32_t format,
                       const uint64_t* modifiers,
                       const int modifiers_count);

    /**
     * @brief Get the underlying gbm_device
     *
     * @return gbm_device* A pointer to the underlying gbm_device
     */
    gbm_device* Get() const { return m_device; }

    /**
     * @brief A wrapper for gbm_surface to allow OOP and RAII
     *
     */
    class CGBMSurface
    {
    public:
      CGBMSurface(const CGBMSurface&) = delete;
      CGBMSurface& operator=(const CGBMSurface&) = delete;
      explicit CGBMSurface(gbm_surface* surface);
      /*!
       * \brief Hades: destroys the gbm_surface, after the EGL surface made of it (CreateSurface()
       *        makes a new one only after the window's EGL surface is gone, and EGL destroys every
       *        buffer of its gbm_surface with it, also those that Kodi holds locked). Those are
       *        not given back to it then; buffers that stand for the window's (IOwnBuffers) are.
       *        (Before, this object was never freed: the deleter only destroyed the gbm_surface.)
       */
      ~CGBMSurface();

      /**
       * @brief Get the underlying gbm_surface
       *
       * @return gbm_surface* A pointer to the underlying gbm_surface
       */
      gbm_surface* Get() const { return m_surface; }

      /**
       * @brief A wrapper for gbm_bo to allow OOP and RAII
       *
       */
      class CGBMSurfaceBuffer
      {
      public:
        CGBMSurfaceBuffer(const CGBMSurfaceBuffer&) = delete;
        CGBMSurfaceBuffer& operator=(const CGBMSurfaceBuffer&) = delete;
        explicit CGBMSurfaceBuffer(gbm_surface* surface);
        //! Hades: the front buffer of buffers that stand for the window's (IOwnBuffers)
        explicit CGBMSurfaceBuffer(const std::shared_ptr<IOwnBuffers>& own);
        ~CGBMSurfaceBuffer();

        /**
         * @brief Get the underlying gbm_bo
         *
         * @return gbm_bo* A pointer to the underlying gbm_bo
         */
        gbm_bo* Get() const { return m_buffer; }
        //! Hades: one of the buffers that stand for the window's
        bool Own() const { return m_ownBuffer; }
        //! Hades: a buffer of the window's gbm_surface that went with its EGL surface: not given
        //! back to it (~CGBMSurface())
        void Abandon()
        {
          if (!m_ownBuffer)
            m_surface = nullptr;
        }

      private:
        gbm_surface* m_surface{nullptr};
        gbm_bo* m_buffer{nullptr};
        //! Hades: given back to these, while they exist (a buffer of buffers that are gone is not
        //! used: only the newest of the queue is handed out)
        std::weak_ptr<IOwnBuffers> m_own;
        bool m_ownBuffer{false};
      };

      /**
       * @brief Lock the surface's current front buffer.
       *
       * @return CGBMSurfaceBuffer* A pointer to a CGBMSurfaceBuffer object
       */
      CGBMSurfaceBuffer& LockFrontBuffer();

      /**
       * @brief Hades: the buffer that LockFrontBuffer() locked last never reached the screen (the
       * driver refused its commit, also the one that falls back to the request before it): it is
       * given back now, so that the queue holds only buffers that are on the screen or on their
       * way to it. LockFrontBuffer() gives back the oldest buffer when the implementation has none
       * left to draw into, which is off the screen only while every buffer after it went out:
       * kept in the queue, two refused frames in a row (with Mesa's four buffers) gave back the
       * buffer that the screen still showed, and the frame after them was drawn into it. Nothing is
       * done where bo is not the newest buffer of the queue.
       */
      void GiveBackRefused(gbm_bo* bo);

      // Atomic presentation of one buffer at a time: retain the current scanout on failure.
      gbm_bo* LockTransactionalBuffer();
      // ahead: the commit did not wait for its flip, so the buffer that was the scanout stays
      // on the screen until then. It is kept until the next call, which the caller makes only
      // after that flip, or until ReleaseRetiredBuffer().
      void CompleteTransactionalBuffer(bool presented, bool ahead = false);
      void ReleaseRetiredBuffer() { m_retiredBuffer.reset(); }
      // Hades: the buffer of the last transactional commit that was presented (none: nullptr)
      gbm_bo* ScanoutBuffer() const { return m_scanoutBuffer ? m_scanoutBuffer->Get() : nullptr; }
      // A buffer is left to draw the next frame into
      bool HasFreeBuffers() const;
      // Hades: the most buffers of the window that Kodi held locked at once when the
      // implementation said it had none left to draw into (LockFrontBuffer()): how many it lets
      // Kodi hold. 0 while it has not said so.
      size_t MostHeld() const { return m_mostHeld; }
      void EndTransactionalMode();
      //! Hades: from now on the buffers that are locked, given back and drawn into are these, which
      //! stand for the window's; nullptr: the window's again. Buffers of the other kind that the
      //! queue holds are given back as the queue goes on (LockFrontBuffer()).
      void SetOwnBuffers(std::shared_ptr<IOwnBuffers> own) { m_own = std::move(own); }
      //! Hades: each buffer of the window that Kodi holds locked (the queue, and those of the
      //! transactional commits): the one that the screen shows is one of them
      void ForEachWindowBuffer(const std::function<void(gbm_bo*)>& visit) const;

    private:
      gbm_surface* m_surface{nullptr};
      //! (Hades: a deque, so that the newest can be given back: GiveBackRefused())
      std::deque<std::unique_ptr<CGBMSurfaceBuffer>> m_buffers;
      std::unique_ptr<CGBMSurfaceBuffer> m_scanoutBuffer;
      std::unique_ptr<CGBMSurfaceBuffer> m_pendingBuffer;
      std::unique_ptr<CGBMSurfaceBuffer> m_retiredBuffer;
      size_t m_mostHeld{0};
      std::shared_ptr<IOwnBuffers> m_own; //!< (Hades) SetOwnBuffers()
      size_t m_ownQueued{0}; //!< (Hades) buffers of IOwnBuffers in m_buffers
      //! (Hades) a lock of the front buffer of the kind that is drawn into
      std::unique_ptr<CGBMSurfaceBuffer> MakeBuffer() const;
    };

    /**
     * @brief Get the CGBMSurface object
     *
     * @return CGBMSurface* A pointer to the CGBMSurface object
     */
    CGBMDevice::CGBMSurface& GetSurface() const { return *m_surface; }
    //! Hades: a surface was made (GetSurface() may be asked)
    bool HasSurface() const { return m_surface != nullptr; }

  private:
    gbm_device* m_device{nullptr};

    // (Hades: the surface destroys its gbm_surface itself, ~CGBMSurface())
    std::unique_ptr<CGBMSurface> m_surface;
  };

  /**
   * @brief Get the CGBMDevice object
   *
   * @return CGBMDevice* A pointer to the CGBMDevice object
   */
  CGBMUtils::CGBMDevice& GetDevice() const { return *m_device; }

private:
  struct CGBMDeviceDeleter
  {
    void operator()(CGBMDevice* p) const
    {
      if (p)
        gbm_device_destroy(p->Get());
    }
  };
  std::unique_ptr<CGBMDevice, CGBMDeviceDeleter> m_device;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
