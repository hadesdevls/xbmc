/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "OwnScanout.h"

#include "rendering/OutputFramebuffer.h"
#include "utils/log.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>

#include <drm_fourcc.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xf86drm.h>

#include "system_gl.h"

#ifndef GL_BGRA_EXT
#define GL_BGRA_EXT 0x80E1
#endif

using namespace KODI::WINDOWING::GBM;

namespace
{
std::string FourCC(uint32_t format)
{
  std::string text;
  for (int i = 0; i < 4; ++i)
  {
    const char c = static_cast<char>((format >> (8 * i)) & 0xff);
    text += (c >= 32 && c < 127) ? c : '?';
  }
  return text;
}

bool HasEGLExtension(EGLDisplay display, const char* name)
{
  const char* list = eglQueryString(display, EGL_EXTENSIONS);
  if (!list)
    return false;
  const size_t length = std::strlen(name);
  for (const char* at = std::strstr(list, name); at; at = std::strstr(at + length, name))
    if ((at == list || at[-1] == ' ') && (at[length] == ' ' || at[length] == '\0'))
      return true;
  return false;
}

// 10-bit codes that a buffer of 8 bits does not keep: each one comes back as another after
// round(code * 255 / 1023) and round(byte * 1023 / 255). Distinct per component, so that a
// component read from another place is seen too.
constexpr unsigned int PROBE_CODES[4][3] = {{1, 2, 3}, {513, 515, 1021}, {1022, 1, 513}, {3, 1022, 515}};
// Values that a half float holds exactly and 8 bits do not (steps of 2^-10 to 2^-12)
constexpr float PROBE_FLOATS[4][3] = {{0.0009765625f, 0.5009765625f, 0.25024414062f},
                                      {0.75048828125f, 0.99951171875f, 0.0009765625f},
                                      {0.25024414062f, 0.0009765625f, 0.99951171875f},
                                      {0.5009765625f, 0.75048828125f, 0.5009765625f}};
// 8-bit codes, distinct per component, for the buffers of 8 bits of a frame-packed mode: each one
// comes back as it was written, or the buffer is not one that Kodi can draw into and read
constexpr unsigned int PROBE_BYTES[4][3] = {
    {1, 2, 3}, {128, 129, 254}, {254, 1, 128}, {3, 254, 129}};

// The clear colour of a probe pixel, in the depth of the buffer
void ProbeColour(int pixel, int bits)
{
  if (bits == 16)
    glClearColor(PROBE_FLOATS[pixel][0], PROBE_FLOATS[pixel][1], PROBE_FLOATS[pixel][2], 1.0f);
  else if (bits == 8)
    glClearColor(PROBE_BYTES[pixel][0] / 255.0f, PROBE_BYTES[pixel][1] / 255.0f,
                 PROBE_BYTES[pixel][2] / 255.0f, 1.0f);
  else
    glClearColor(PROBE_CODES[pixel][0] / 1023.0f, PROBE_CODES[pixel][1] / 1023.0f,
                 PROBE_CODES[pixel][2] / 1023.0f, 1.0f);
}

// (Hades) A dumb buffer of the driver, of 32 bits a pixel, as a buffer of GBM: made on the DRM file
// of the GBM device, given a dma-buf, its handle closed at once (the dma-buf holds the memory:
// drm_gem_prime_export() takes a reference of the object), and imported into GBM by the dma-buf, so
// that the buffer of GBM holds the only handle of it on that file and gbm_bo_destroy() closes nothing
// else. Its pitch is the driver's (DRM_IOCTL_MODE_CREATE_DUMB).
gbm_bo* MakeDumb(gbm_device* device,
                 int drmFd,
                 int width,
                 int height,
                 uint32_t format,
                 uint32_t& pitch,
                 std::string& failed)
{
  drm_mode_create_dumb create{};
  create.width = static_cast<uint32_t>(width);
  create.height = static_cast<uint32_t>(height);
  create.bpp = 32;
  if (drmIoctl(drmFd, DRM_IOCTL_MODE_CREATE_DUMB, &create) != 0)
  {
    failed = "the driver could not make a dumb buffer of " + std::to_string(width) + "x" +
             std::to_string(height) + " (" + std::strerror(errno) + ")";
    return nullptr;
  }
  int fd = -1;
  const int exported = drmPrimeHandleToFD(drmFd, create.handle, DRM_CLOEXEC | DRM_RDWR, &fd);
  const int exportError = errno;
  drm_mode_destroy_dumb destroy{};
  destroy.handle = create.handle;
  drmIoctl(drmFd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
  if (exported != 0 || fd < 0)
  {
    failed = std::string("the dumb buffer has no dma-buf (") + std::strerror(exportError) + ")";
    return nullptr;
  }

  gbm_bo* bo = nullptr;
#if defined(HAS_GBM_MODIFIERS)
  gbm_import_fd_modifier_data data{};
  data.width = create.width;
  data.height = create.height;
  data.format = format;
  data.num_fds = 1;
  data.fds[0] = fd;
  data.strides[0] = static_cast<int>(create.pitch);
  data.offsets[0] = 0;
  data.modifier = DRM_FORMAT_MOD_LINEAR;
  bo = gbm_bo_import(device, GBM_BO_IMPORT_FD_MODIFIER, &data,
                     GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
#else
  gbm_import_fd_data data{};
  data.fd = fd;
  data.width = create.width;
  data.height = create.height;
  data.stride = create.pitch;
  data.format = format;
  bo = gbm_bo_import(device, GBM_BO_IMPORT_FD, &data, GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
#endif
  const int importError = errno;
  // (GBM holds the buffer by its own handle now: the descriptor is not needed any more)
  close(fd);
  if (!bo)
  {
    failed =
        std::string("GBM could not import the dumb buffer (") + std::strerror(importError) + ")";
    return nullptr;
  }
  pitch = create.pitch;
  return bo;
}

// (Hades) The buffer of GBM made of a dumb buffer, mapped for the processor to write into
uint8_t* MapDumb(int drmFd, gbm_bo* bo, size_t size, std::string& failed)
{
  drm_mode_map_dumb map{};
  map.handle = gbm_bo_get_handle(bo).u32;
  if (drmIoctl(drmFd, DRM_IOCTL_MODE_MAP_DUMB, &map) != 0)
  {
    failed = std::string("the dumb buffer cannot be mapped (") + std::strerror(errno) + ")";
    return nullptr;
  }
  void* address = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, drmFd,
                       static_cast<off_t>(map.offset));
  if (address == MAP_FAILED)
  {
    failed = std::string("the dumb buffer cannot be mapped (") + std::strerror(errno) + ")";
    return nullptr;
  }
  return static_cast<uint8_t*>(address);
}

bool HasGLExtension(const char* name)
{
  const char* list = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
  if (!list)
    return false;
  const size_t length = std::strlen(name);
  for (const char* at = std::strstr(list, name); at; at = std::strstr(at + length, name))
    if ((at == list || at[-1] == ' ') && (at[length] == ' ' || at[length] == '\0'))
      return true;
  return false;
}

float HalfToFloat(uint16_t half)
{
  const int exponent = (half >> 10) & 0x1f;
  const int mantissa = half & 0x3ff;
  const float sign = (half & 0x8000) ? -1.0f : 1.0f;
  if (exponent == 0)
    return sign * std::ldexp(static_cast<float>(mantissa), -24);
  if (exponent == 31)
    return sign * INFINITY;
  return sign * std::ldexp(static_cast<float>(mantissa + 1024), exponent - 25);
}
} // namespace

bool COwnScanout::Supported(uint32_t format)
{
  return Bits(format) != 0;
}

int COwnScanout::Bits(uint32_t format)
{
  switch (format)
  {
    // (Hades: the buffers of a frame-packed mode of nvidia-drm, of the format of the window)
    case DRM_FORMAT_ARGB8888:
    case DRM_FORMAT_XRGB8888:
    case DRM_FORMAT_ABGR8888:
    case DRM_FORMAT_XBGR8888:
      return 8;
    case DRM_FORMAT_ABGR2101010:
    case DRM_FORMAT_XBGR2101010:
    case DRM_FORMAT_ARGB2101010:
    case DRM_FORMAT_XRGB2101010:
      return 10;
    case DRM_FORMAT_ABGR16161616F:
    case DRM_FORMAT_XBGR16161616F:
      return 16;
    default:
      return 0;
  }
}

bool COwnScanout::IsFloat(uint32_t format)
{
  return Bits(format) == 16;
}

std::optional<bool> COwnScanout::MemoryIsBgra(uint32_t format)
{
  switch (format)
  {
    case DRM_FORMAT_ARGB8888:
    case DRM_FORMAT_XRGB8888:
      return true;
    case DRM_FORMAT_ABGR8888:
    case DRM_FORMAT_XBGR8888:
      return false;
    default:
      return std::nullopt;
  }
}

bool COwnScanout::CopyRowsFlipped(const uint8_t* rows,
                                  int width,
                                  int height,
                                  bool rowsBgra,
                                  uint32_t format,
                                  uint8_t* target,
                                  uint32_t pitch)
{
  const std::optional<bool> bgra = MemoryIsBgra(format);
  const size_t rowBytes = static_cast<size_t>(width) * 4;
  if (!bgra || !rows || !target || width <= 0 || height <= 0 || pitch < rowBytes)
    return false;
  const bool swap = *bgra != rowsBgra;
  std::vector<uint8_t> row(swap ? rowBytes : 0);
  for (int r = 0; r < height; ++r)
  {
    // (row 0 of what glReadPixels() gives is the bottom row of the picture)
    const uint8_t* from = rows + static_cast<size_t>(r) * rowBytes;
    uint8_t* to = target + static_cast<size_t>(height - 1 - r) * pitch;
    if (!swap)
    {
      std::memcpy(to, from, rowBytes);
      continue;
    }
    // (red and blue exchanged in a row of its own, then written whole: the buffer may be memory
    // of the card, written through a write-combined mapping)
    for (size_t i = 0; i < rowBytes; i += 4)
    {
      row[i] = from[i + 2];
      row[i + 1] = from[i + 1];
      row[i + 2] = from[i];
      row[i + 3] = from[i + 3];
    }
    std::memcpy(to, row.data(), rowBytes);
  }
  return true;
}

EGLImageKHR COwnScanout::ImportDmaBuf(EGLDisplay display, const OwnDmaBuf& buffer,
                                      std::string& failed)
{
  if (!HasEGLExtension(display, "EGL_EXT_image_dma_buf_import"))
  {
    failed = "EGL cannot import a buffer (no EGL_EXT_image_dma_buf_import)";
    return EGL_NO_IMAGE_KHR;
  }
  const bool modifiers = HasEGLExtension(display, "EGL_EXT_image_dma_buf_import_modifiers");
  if (buffer.hasModifier && !modifiers && buffer.modifier != DRM_FORMAT_MOD_LINEAR)
  {
    failed = "EGL cannot be told the layout of the buffer (no "
             "EGL_EXT_image_dma_buf_import_modifiers)";
    return EGL_NO_IMAGE_KHR;
  }
  const auto create =
      reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
  if (!create || buffer.planes < 1 || buffer.planes > 4)
  {
    failed = "EGL has no eglCreateImageKHR, or the buffer has no planes";
    return EGL_NO_IMAGE_KHR;
  }

  static constexpr EGLint FD[4] = {EGL_DMA_BUF_PLANE0_FD_EXT, EGL_DMA_BUF_PLANE1_FD_EXT,
                                   EGL_DMA_BUF_PLANE2_FD_EXT, EGL_DMA_BUF_PLANE3_FD_EXT};
  static constexpr EGLint OFFSET[4] = {EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGL_DMA_BUF_PLANE1_OFFSET_EXT,
                                       EGL_DMA_BUF_PLANE2_OFFSET_EXT, EGL_DMA_BUF_PLANE3_OFFSET_EXT};
  static constexpr EGLint PITCH[4] = {EGL_DMA_BUF_PLANE0_PITCH_EXT, EGL_DMA_BUF_PLANE1_PITCH_EXT,
                                      EGL_DMA_BUF_PLANE2_PITCH_EXT, EGL_DMA_BUF_PLANE3_PITCH_EXT};
  static constexpr EGLint LO[4] = {
      EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT,
      EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT};
  static constexpr EGLint HI[4] = {
      EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT,
      EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT};

  std::vector<EGLint> attributes = {EGL_WIDTH, buffer.width, EGL_HEIGHT, buffer.height,
                                    EGL_LINUX_DRM_FOURCC_EXT, static_cast<EGLint>(buffer.fourcc)};
  for (int plane = 0; plane < buffer.planes; ++plane)
  {
    attributes.insert(attributes.end(),
                      {FD[plane], buffer.fd[plane], OFFSET[plane],
                       static_cast<EGLint>(buffer.offset[plane]), PITCH[plane],
                       static_cast<EGLint>(buffer.pitch[plane])});
    if (buffer.hasModifier && modifiers)
      attributes.insert(attributes.end(),
                        {LO[plane], static_cast<EGLint>(buffer.modifier & 0xffffffff), HI[plane],
                         static_cast<EGLint>(buffer.modifier >> 32)});
  }
  attributes.push_back(EGL_NONE);

  EGLImageKHR image =
      create(display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attributes.data());
  if (image == EGL_NO_IMAGE_KHR)
    failed = "EGL refused to import the buffer (eglCreateImageKHR: error 0x" +
             [](EGLint error)
             {
               char text[16];
               snprintf(text, sizeof(text), "%x", static_cast<unsigned int>(error));
               return std::string(text);
             }(eglGetError()) +
             ")";
  return image;
}

bool COwnScanout::MakeTarget(EGLImageKHR image, unsigned int& renderbuffer,
                             unsigned int& framebuffer, std::string& failed)
{
  renderbuffer = framebuffer = 0;
  const auto storage = reinterpret_cast<PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC>(
      eglGetProcAddress("glEGLImageTargetRenderbufferStorageOES"));
  if (!storage)
  {
    failed = "GL cannot draw into an EGL image (no glEGLImageTargetRenderbufferStorageOES)";
    return false;
  }
  GLint previousFramebuffer = 0, previousRenderbuffer = 0;
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer);
  glGetIntegerv(GL_RENDERBUFFER_BINDING, &previousRenderbuffer);
  while (glGetError() != GL_NO_ERROR)
  {
  }

  GLuint rb = 0, fb = 0;
  glGenRenderbuffers(1, &rb);
  glBindRenderbuffer(GL_RENDERBUFFER, rb);
  storage(GL_RENDERBUFFER, static_cast<GLeglImageOES>(image));
  const GLenum storageError = glGetError();
  glGenFramebuffers(1, &fb);
  glBindFramebuffer(GL_FRAMEBUFFER, fb);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
  const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previousFramebuffer));
  glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(previousRenderbuffer));

  if (storageError != GL_NO_ERROR || status != GL_FRAMEBUFFER_COMPLETE)
  {
    char text[96];
    snprintf(text, sizeof(text),
             "GL cannot draw into the imported buffer (storage error 0x%x, framebuffer status 0x%x)",
             storageError, status);
    failed = text;
    glDeleteFramebuffers(1, &fb);
    glDeleteRenderbuffers(1, &rb);
    return false;
  }
  renderbuffer = rb;
  framebuffer = fb;
  return true;
}

void COwnScanout::FlipBlit(unsigned int source, unsigned int target, int width, int height)
{
  GLint draw = 0, read = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
  glDisable(GL_SCISSOR_TEST);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
  // The destination rectangle runs from the top row to the bottom one: OpenGL ES 3.0 reverses the
  // picture in that direction (NEAREST: each value is copied as it is, 1:1)
  glBlitFramebuffer(0, 0, width, height, 0, height, width, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(draw));
  glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read));
  if (scissor)
    glEnable(GL_SCISSOR_TEST);
}

bool COwnScanout::FlipProbe(
    unsigned int frame, unsigned int target, int width, int height, int bits, std::string& failed)
{
  const bool floating = bits == 16;
  GLint draw = 0, read = 0, box[4]{}, packAlignment = 4, packBuffer = 0;
  GLfloat clear[4]{};
  GLboolean mask[4]{};
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
  glGetIntegerv(GL_SCISSOR_BOX, box);
  glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
  glGetBooleanv(GL_COLOR_WRITEMASK, mask);
  glGetIntegerv(GL_PACK_ALIGNMENT, &packAlignment);
  glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &packBuffer);
  while (glGetError() != GL_NO_ERROR)
  {
  }

  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  glPixelStorei(GL_PACK_ALIGNMENT, 4);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

  // Black in both, then the four pixels in the bottom row of the frame
  glDisable(GL_SCISSOR_TEST);
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  glBindFramebuffer(GL_FRAMEBUFFER, target);
  glClear(GL_COLOR_BUFFER_BIT);
  glBindFramebuffer(GL_FRAMEBUFFER, frame);
  glClear(GL_COLOR_BUFFER_BIT);
  glEnable(GL_SCISSOR_TEST);
  for (int pixel = 0; pixel < 4; ++pixel)
  {
    glScissor(pixel, 0, 1, 1);
    ProbeColour(pixel, bits);
    glClear(GL_COLOR_BUFFER_BIT);
  }
  glDisable(GL_SCISSOR_TEST);

  FlipBlit(frame, target, width, height);
  const GLenum blitError = glGetError();

  bool same = true;
  char text[200] = "";
  if (blitError != GL_NO_ERROR)
  {
    snprintf(text, sizeof(text), "the GPU could not flip a frame into the buffer (GL error 0x%x)",
             blitError);
    failed = text;
    same = false;
  }

  // (row 0 is the bottom row of the picture in OpenGL: the pixels went to the top row, height - 1,
  // and nothing is left in the row where they were)
  glBindFramebuffer(GL_READ_FRAMEBUFFER, target);
  for (int pass = 0; same && pass < 2; ++pass)
  {
    const int row = pass == 0 ? height - 1 : 0;
    for (int pixel = 0; same && pixel < 4; ++pixel)
    {
      double value[3]{};
      double expected[3]{};
      if (floating)
      {
        float values[4]{};
        glReadPixels(pixel, row, 1, 1, GL_RGBA, GL_FLOAT, values);
        if (glGetError() != GL_NO_ERROR)
        {
          GLint format = 0, type = 0;
          glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_FORMAT, &format);
          glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_TYPE, &type);
          uint16_t halves[4]{};
          if (format == GL_RGBA && type == GL_HALF_FLOAT)
            glReadPixels(pixel, row, 1, 1, GL_RGBA, GL_HALF_FLOAT, halves);
          if (format != GL_RGBA || type != GL_HALF_FLOAT || glGetError() != GL_NO_ERROR)
          {
            failed = "the buffer cannot be read back as floats";
            same = false;
            break;
          }
          for (int i = 0; i < 4; ++i)
            values[i] = HalfToFloat(halves[i]);
        }
        for (int c = 0; c < 3; ++c)
        {
          value[c] = static_cast<double>(values[c]);
          expected[c] = pass == 0 ? static_cast<double>(PROBE_FLOATS[pixel][c]) : 0.0;
        }
      }
      else if (bits == 8)
      {
        uint8_t bytes[4]{};
        glReadPixels(pixel, row, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, bytes);
        if (glGetError() != GL_NO_ERROR)
        {
          failed = "the buffer cannot be read back as 8-bit values";
          same = false;
          break;
        }
        for (int c = 0; c < 3; ++c)
        {
          value[c] = static_cast<double>(bytes[c]);
          expected[c] = pass == 0 ? PROBE_BYTES[pixel][c] : 0.0;
        }
      }
      else
      {
        GLuint packed = 0;
        glReadPixels(pixel, row, 1, 1, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, &packed);
        if (glGetError() != GL_NO_ERROR)
        {
          failed = "the buffer cannot be read back as 10-bit values";
          same = false;
          break;
        }
        for (int c = 0; c < 3; ++c)
        {
          value[c] = static_cast<double>((packed >> (10 * c)) & 0x3ff);
          expected[c] = pass == 0 ? PROBE_CODES[pixel][c] : 0.0;
        }
      }
      for (int c = 0; c < 3; ++c)
        if (value[c] != expected[c])
        {
          snprintf(text, sizeof(text),
                   "the GPU's flip of a frame did not give the values written (%.9g for %.9g in "
                   "the %s row, pixel %d component %d)",
                   value[c], expected[c], pass == 0 ? "top" : "bottom", pixel, c);
          failed = text;
          same = false;
          break;
        }
    }
  }

  // Black, before anything is shown through it
  glBindFramebuffer(GL_FRAMEBUFFER, target);
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);

  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(draw));
  glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read));
  glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(packBuffer));
  glPixelStorei(GL_PACK_ALIGNMENT, packAlignment);
  glColorMask(mask[0], mask[1], mask[2], mask[3]);
  glClearColor(clear[0], clear[1], clear[2], clear[3]);
  glScissor(box[0], box[1], box[2], box[3]);
  if (scissor)
    glEnable(GL_SCISSOR_TEST);
  return same;
}

bool COwnScanout::Probe(unsigned int framebuffer, int bits, std::string& failed)
{
  const bool floating = bits == 16;
  GLint draw = 0, read = 0, box[4]{}, packAlignment = 4, packBuffer = 0;
  GLfloat clear[4]{};
  GLboolean mask[4]{};
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
  glGetIntegerv(GL_SCISSOR_BOX, box);
  glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
  glGetBooleanv(GL_COLOR_WRITEMASK, mask);
  glGetIntegerv(GL_PACK_ALIGNMENT, &packAlignment);
  glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &packBuffer);
  while (glGetError() != GL_NO_ERROR)
  {
  }

  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  glPixelStorei(GL_PACK_ALIGNMENT, 4);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glEnable(GL_SCISSOR_TEST);
  GLint redBits = 0;
  glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                        GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE, &redBits);
  for (int pixel = 0; pixel < 4; ++pixel)
  {
    glScissor(pixel, 0, 1, 1);
    ProbeColour(pixel, bits);
    glClear(GL_COLOR_BUFFER_BIT);
  }

  bool same = true;
  std::string read10;
  char text[160] = "";
  if (floating)
  {
    // Half floats are read as floats (EXT_color_buffer_half_float, OpenGL ES 3.2), or in the
    // format and type that the implementation names for the framebuffer
    float values[16]{};
    glReadPixels(0, 0, 4, 1, GL_RGBA, GL_FLOAT, values);
    if (glGetError() != GL_NO_ERROR)
    {
      GLint format = 0, type = 0;
      glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_FORMAT, &format);
      glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_TYPE, &type);
      uint16_t halves[16]{};
      if (format == GL_RGBA && type == GL_HALF_FLOAT)
        glReadPixels(0, 0, 4, 1, GL_RGBA, GL_HALF_FLOAT, halves);
      if (format != GL_RGBA || type != GL_HALF_FLOAT || glGetError() != GL_NO_ERROR)
      {
        failed = "the buffer cannot be read back as floats";
        same = false;
      }
      for (int i = 0; i < 16; ++i)
        values[i] = HalfToFloat(halves[i]);
    }
    for (int pixel = 0; same && pixel < 4; ++pixel)
      for (int c = 0; c < 3; ++c)
        if (values[pixel * 4 + c] != PROBE_FLOATS[pixel][c])
        {
          snprintf(text, sizeof(text),
                   "a value of the buffer did not come back as it was written (%.9g for %.9g, "
                   "pixel %d component %d; %d bits of red)",
                   static_cast<double>(values[pixel * 4 + c]),
                   static_cast<double>(PROBE_FLOATS[pixel][c]), pixel, c, redBits);
          failed = text;
          same = false;
          break;
        }
  }
  else if (bits == 8)
  {
    uint8_t bytes[16]{};
    glReadPixels(0, 0, 4, 1, GL_RGBA, GL_UNSIGNED_BYTE, bytes);
    if (glGetError() != GL_NO_ERROR)
    {
      failed = "the buffer cannot be read back";
      same = false;
    }
    for (int pixel = 0; same && pixel < 4; ++pixel)
      for (int c = 0; c < 3; ++c)
        if (bytes[pixel * 4 + c] != PROBE_BYTES[pixel][c])
        {
          snprintf(text, sizeof(text),
                   "an 8-bit value did not come back as it was written (%u for %u, pixel %d "
                   "component %d; %d bits of red)",
                   static_cast<unsigned int>(bytes[pixel * 4 + c]), PROBE_BYTES[pixel][c], pixel, c,
                   redBits);
          failed = text;
          same = false;
          break;
        }
  }
  else
  {
    unsigned int codes[4][3]{};
    GLuint packed[4]{};
    glReadPixels(0, 0, 4, 1, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, packed);
    if (glGetError() == GL_NO_ERROR)
    {
      for (int pixel = 0; pixel < 4; ++pixel)
        for (int c = 0; c < 3; ++c)
          codes[pixel][c] = (packed[pixel] >> (10 * c)) & 0x3ff;
    }
    else
    {
      // Not a framebuffer of 10 bits (OpenGL ES reads one of RGB10_A2 so, and no other): read as
      // bytes, and the codes that they stand for compared all the same, to say what it lost
      uint8_t bytes[16]{};
      glReadPixels(0, 0, 4, 1, GL_RGBA, GL_UNSIGNED_BYTE, bytes);
      if (glGetError() != GL_NO_ERROR)
      {
        failed = "the buffer cannot be read back";
        same = false;
      }
      for (int pixel = 0; pixel < 4; ++pixel)
        for (int c = 0; c < 3; ++c)
          codes[pixel][c] =
              static_cast<unsigned int>(std::lround(bytes[pixel * 4 + c] * 1023.0 / 255.0));
    }
    for (int pixel = 0; same && pixel < 4; ++pixel)
      for (int c = 0; c < 3; ++c)
        if (codes[pixel][c] != PROBE_CODES[pixel][c])
        {
          snprintf(text, sizeof(text),
                   "a 10-bit value did not come back as it was written (%u for %u, pixel %d "
                   "component %d; %d bits of red)",
                   codes[pixel][c], PROBE_CODES[pixel][c], pixel, c, redBits);
          failed = text;
          same = false;
          break;
        }
  }

  // Black, before anything is shown through it
  glDisable(GL_SCISSOR_TEST);
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);

  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(draw));
  glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read));
  glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(packBuffer));
  glPixelStorei(GL_PACK_ALIGNMENT, packAlignment);
  glColorMask(mask[0], mask[1], mask[2], mask[3]);
  glClearColor(clear[0], clear[1], clear[2], clear[3]);
  glScissor(box[0], box[1], box[2], box[3]);
  if (scissor)
    glEnable(GL_SCISSOR_TEST);
  return same;
}

std::shared_ptr<COwnScanout> COwnScanout::Create(gbm_device* device,
                                                 EGLDisplay display,
                                                 int width,
                                                 int height,
                                                 uint32_t format,
                                                 const std::vector<uint64_t>& modifiers,
                                                 bool flipOnGpu,
                                                 bool linear,
                                                 std::string& failed,
                                                 Memory memory,
                                                 int drmFd)
{
  if (!Supported(format))
  {
    failed = "the format " + FourCC(format) + " is not one of 8 or 10 bits or of half floats";
    return nullptr;
  }
  const int bits = Bits(format);
  std::shared_ptr<COwnScanout> own(new COwnScanout());
  own->m_display = display;
  own->m_width = width;
  own->m_height = height;
  own->m_format = format;

  own->m_memory = memory;
  if (memory == Memory::DUMB && (drmFd < 0 || !flipOnGpu || bits != 8 || !MemoryIsBgra(format)))
  {
    failed = "dumb buffers are made only of 8 bits, with the DRM file, flipped by the GPU or "
             "copied (the format " +
             FourCC(format) + ")";
    return nullptr;
  }

  for (unsigned int i = 0; i < BUFFERS; ++i)
  {
    own->m_buffers.emplace_back();
    Buffer& buffer = own->m_buffers.back();
    // (Hades: the driver's dumb buffers, made and given to GBM: MakeDumb())
    if (memory == Memory::DUMB)
    {
      buffer.bo = MakeDumb(device, drmFd, width, height, format, buffer.pitch, failed);
      if (!buffer.bo)
        return nullptr;
    }
#if defined(HAS_GBM_MODIFIERS)
    if (!buffer.bo && !modifiers.empty())
      buffer.bo = gbm_bo_create_with_modifiers2(device, width, height, format, modifiers.data(),
                                                static_cast<unsigned int>(modifiers.size()),
                                                GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
#endif
    // (Hades: buffers whose lines have to lie one after another, a frame-packed mode of
    // nvidia-drm, say so where they are made without modifiers)
    if (!buffer.bo)
      buffer.bo = gbm_bo_create(device, width, height, format,
                                GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING |
                                    (linear ? static_cast<uint32_t>(GBM_BO_USE_LINEAR) : 0u));
    if (!buffer.bo)
    {
      failed = "GBM could not allocate a " + std::to_string(width) + "x" + std::to_string(height) +
               " buffer of " + FourCC(format) + " for scanout and rendering (" +
               std::strerror(errno) + ")";
      return nullptr;
    }

    OwnDmaBuf dmabuf;
    dmabuf.fourcc = format;
    dmabuf.width = width;
    dmabuf.height = height;
#if defined(HAS_GBM_MODIFIERS)
    dmabuf.planes = gbm_bo_get_plane_count(buffer.bo);
    dmabuf.modifier = gbm_bo_get_modifier(buffer.bo);
    dmabuf.hasModifier = dmabuf.modifier != DRM_FORMAT_MOD_INVALID;
#else
    dmabuf.planes = 1;
    dmabuf.modifier = DRM_FORMAT_MOD_LINEAR;
#endif
    if (dmabuf.planes < 1 || dmabuf.planes > 4)
    {
      failed = "the buffer that GBM allocated has " + std::to_string(dmabuf.planes) + " planes";
      return nullptr;
    }
    const int fd = gbm_bo_get_fd(buffer.bo);
    if (fd < 0)
    {
      failed = "the buffer that GBM allocated has no file descriptor to import";
      return nullptr;
    }
    for (int plane = 0; plane < dmabuf.planes; ++plane)
    {
      dmabuf.fd[plane] = fd;
#if defined(HAS_GBM_MODIFIERS)
      dmabuf.offset[plane] = gbm_bo_get_offset(buffer.bo, plane);
      dmabuf.pitch[plane] = gbm_bo_get_stride_for_plane(buffer.bo, plane);
#else
      dmabuf.pitch[plane] = gbm_bo_get_stride(buffer.bo);
#endif
    }
    if (i == 0)
      own->m_modifier = dmabuf.modifier;

    // (EGL keeps what it needs of the buffer: the descriptor is closed after the import)
    // (Hades: a dumb buffer that EGL cannot draw into is copied into by the processor: below)
    std::string drawFailed;
    buffer.image = ImportDmaBuf(display, dmabuf, drawFailed);
    close(fd);
    const bool drawn =
        buffer.image != EGL_NO_IMAGE_KHR &&
        MakeTarget(buffer.image, buffer.renderbuffer, buffer.framebuffer, drawFailed) &&
        Probe(buffer.framebuffer, bits, drawFailed);
    if (!drawn)
    {
      if (memory != Memory::DUMB)
      {
        failed = drawFailed;
        return nullptr;
      }
      own->m_copy = true;
      own->m_copyReason = drawFailed;
    }
  }

  // (Hades) Dumb buffers that EGL cannot draw into: each one mapped, black, and written by the
  // processor from the frame read back (CopyOut()); the EGL images and framebuffers made of some of
  // them are given back, so that every frame goes the same way
  if (own->m_copy)
  {
    own->ReleaseTargets();
    for (Buffer& buffer : own->m_buffers)
    {
      buffer.mapSize = static_cast<size_t>(buffer.pitch) * static_cast<size_t>(height);
      buffer.map = MapDumb(drmFd, buffer.bo, buffer.mapSize, failed);
      if (!buffer.map)
      {
        buffer.mapSize = 0;
        failed = "EGL could not draw into the dumb buffers (" + own->m_copyReason +
                 "), and copying into them failed too: " + failed;
        return nullptr;
      }
      // (opaque black, as the probe of a buffer drawn into leaves it)
      const uint32_t black = 0xff000000u;
      for (size_t offset = 0; offset + 4 <= buffer.mapSize; offset += 4)
        std::memcpy(buffer.map + offset, &black, 4);
    }
    own->m_readBgra = *MemoryIsBgra(format) && HasGLExtension("GL_EXT_read_format_bgra");
  }

  if (flipOnGpu)
  {
    // Where the frame is drawn, upright, in the format of the buffers (RGBA8, RGB10_A2 or RGBA16F)
    GLint previousFramebuffer = 0, previousRenderbuffer = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer);
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &previousRenderbuffer);
    while (glGetError() != GL_NO_ERROR)
    {
    }
    GLuint rb = 0, fb = 0;
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glRenderbufferStorage(GL_RENDERBUFFER,
                          bits == 16 ? GL_RGBA16F : (bits == 8 ? GL_RGBA8 : GL_RGB10_A2), width,
                          height);
    const GLenum storageError = glGetError();
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previousFramebuffer));
    glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(previousRenderbuffer));
    if (storageError != GL_NO_ERROR || status != GL_FRAMEBUFFER_COMPLETE)
    {
      char text[200];
      snprintf(text, sizeof(text),
               "GL cannot make the framebuffer that the frames are drawn into before the GPU "
               "flips them (storage error 0x%x, framebuffer status 0x%x)",
               storageError, status);
      failed = text;
      glDeleteFramebuffers(1, &fb);
      glDeleteRenderbuffers(1, &rb);
      return nullptr;
    }
    own->m_frameRenderbuffer = rb;
    own->m_frameFramebuffer = fb;
    if (!Probe(fb, bits, failed))
      return nullptr;
    // (Hades: or the copy of the processor, where the frames go that way)
    if (own->m_copy
            ? !own->CopyProbe(failed)
            : !FlipProbe(fb, own->m_buffers.front().framebuffer, width, height, bits, failed))
      return nullptr;
  }
  return own;
}

void COwnScanout::ReleaseTargets()
{
  const auto destroy =
      reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
  for (auto& buffer : m_buffers)
  {
    if (buffer.framebuffer)
    {
      if (KODI::RENDERING::OutputFramebuffer() == buffer.framebuffer)
        KODI::RENDERING::SetOutputFramebuffer(0);
      glDeleteFramebuffers(1, &buffer.framebuffer);
      buffer.framebuffer = 0;
    }
    if (buffer.renderbuffer)
    {
      glDeleteRenderbuffers(1, &buffer.renderbuffer);
      buffer.renderbuffer = 0;
    }
    if (buffer.image != EGL_NO_IMAGE_KHR && destroy)
      destroy(m_display, buffer.image);
    buffer.image = EGL_NO_IMAGE_KHR;
  }
}

bool COwnScanout::CopyOut(unsigned int index, std::string& failed)
{
  if (index >= m_buffers.size() || !m_buffers[index].map || !m_frameFramebuffer)
  {
    failed = "there is no buffer to copy the frame into";
    return false;
  }
  GLint read = 0, packAlignment = 4, packBuffer = 0;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  glGetIntegerv(GL_PACK_ALIGNMENT, &packAlignment);
  glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &packBuffer);
  while (glGetError() != GL_NO_ERROR)
  {
  }
  glBindFramebuffer(GL_READ_FRAMEBUFFER, m_frameFramebuffer);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  glPixelStorei(GL_PACK_ALIGNMENT, 4);
  m_rows.resize(static_cast<size_t>(m_width) * static_cast<size_t>(m_height) * 4);
  glReadPixels(0, 0, m_width, m_height, m_readBgra ? GL_BGRA_EXT : GL_RGBA, GL_UNSIGNED_BYTE,
               m_rows.data());
  const GLenum error = glGetError();
  glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read));
  glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(packBuffer));
  glPixelStorei(GL_PACK_ALIGNMENT, packAlignment);
  if (error != GL_NO_ERROR)
  {
    char text[96];
    snprintf(text, sizeof(text), "the frame could not be read back (GL error 0x%x)", error);
    failed = text;
    return false;
  }
  const Buffer& buffer = m_buffers[index];
  if (!CopyRowsFlipped(m_rows.data(), m_width, m_height, m_readBgra, m_format, buffer.map,
                       buffer.pitch))
  {
    failed = "the frame does not fit the buffer";
    return false;
  }
  return true;
}

bool COwnScanout::CopyProbe(std::string& failed)
{
  GLint draw = 0, read = 0, box[4]{};
  GLfloat clear[4]{};
  GLboolean mask[4]{};
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
  glGetIntegerv(GL_SCISSOR_BOX, box);
  glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
  glGetBooleanv(GL_COLOR_WRITEMASK, mask);

  // Black, then the four pixels in the bottom row of the frame, as FlipProbe() draws them
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glBindFramebuffer(GL_FRAMEBUFFER, m_frameFramebuffer);
  glDisable(GL_SCISSOR_TEST);
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  glEnable(GL_SCISSOR_TEST);
  for (int pixel = 0; pixel < 4; ++pixel)
  {
    glScissor(pixel, 0, 1, 1);
    ProbeColour(pixel, 8);
    glClear(GL_COLOR_BUFFER_BIT);
  }
  glDisable(GL_SCISSOR_TEST);

  bool same = CopyOut(0, failed);
  // (the top row of the buffer has the pixels, its bottom row is black; the bytes of a pixel as the
  // format lays them)
  const Buffer& buffer = m_buffers.front();
  const bool bgra = *MemoryIsBgra(m_format);
  for (int pass = 0; same && pass < 2; ++pass)
  {
    const uint8_t* row =
        buffer.map + static_cast<size_t>(pass == 0 ? 0 : m_height - 1) * buffer.pitch;
    for (int pixel = 0; same && pixel < 4; ++pixel)
      for (int c = 0; c < 3; ++c)
      {
        const unsigned int value = row[pixel * 4 + (bgra ? 2 - c : c)];
        const unsigned int expected = pass == 0 ? PROBE_BYTES[pixel][c] : 0;
        if (value != expected)
        {
          char text[200];
          snprintf(text, sizeof(text),
                   "the copy of a frame into the buffer did not give the values written (%u for "
                   "%u in the %s row, pixel %d component %d)",
                   value, expected, pass == 0 ? "top" : "bottom", pixel, c);
          failed = text;
          same = false;
          break;
        }
      }
  }

  // Black, before anything is shown through them
  glBindFramebuffer(GL_FRAMEBUFFER, m_frameFramebuffer);
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  const uint32_t black = 0xff000000u;
  for (size_t offset = 0; offset + 4 <= buffer.mapSize; offset += 4)
    std::memcpy(buffer.map + offset, &black, 4);

  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(draw));
  glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read));
  glColorMask(mask[0], mask[1], mask[2], mask[3]);
  glClearColor(clear[0], clear[1], clear[2], clear[3]);
  glScissor(box[0], box[1], box[2], box[3]);
  if (scissor)
    glEnable(GL_SCISSOR_TEST);
  return same;
}

COwnScanout::~COwnScanout()
{
  const auto destroy =
      reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
  if (m_frameFramebuffer)
  {
    if (KODI::RENDERING::OutputFramebuffer() == m_frameFramebuffer)
      KODI::RENDERING::SetOutputFramebuffer(0);
    glDeleteFramebuffers(1, &m_frameFramebuffer);
  }
  if (m_frameRenderbuffer)
    glDeleteRenderbuffers(1, &m_frameRenderbuffer);
  for (auto& buffer : m_buffers)
  {
    if (buffer.framebuffer)
    {
      // (a framebuffer that is deleted while bound leaves 0, the window's, bound: what stands for
      // the window follows)
      if (KODI::RENDERING::OutputFramebuffer() == buffer.framebuffer)
        KODI::RENDERING::SetOutputFramebuffer(0);
      glDeleteFramebuffers(1, &buffer.framebuffer);
    }
    if (buffer.renderbuffer)
      glDeleteRenderbuffers(1, &buffer.renderbuffer);
    if (buffer.image != EGL_NO_IMAGE_KHR && destroy)
      destroy(m_display, buffer.image);
    // (Hades: the mapping of a dumb buffer that the frames were copied into)
    if (buffer.map)
      munmap(buffer.map, buffer.mapSize);
    // (the framebuffer of the kernel made for it goes with it: CDRMUtils::DrmFbGetFromBo())
    if (buffer.bo)
      gbm_bo_destroy(buffer.bo);
  }
}

gbm_bo* COwnScanout::LockFront()
{
  const int index = m_ring.LockFront();
  return index >= 0 ? m_buffers[index].bo : nullptr;
}

void COwnScanout::Release(gbm_bo* bo)
{
  for (unsigned int i = 0; i < m_buffers.size(); ++i)
    if (m_buffers[i].bo == bo)
    {
      m_ring.Release(static_cast<int>(i));
      return;
    }
}

bool COwnScanout::Swap(bool finish)
{
  // The frame was drawn upright into the framebuffer of its own: the GPU flips it into the buffer
  // that was chosen for it, which goes to the screen (a frame with no buffer chosen is not
  // flipped anywhere: below)
  // (Hades: or, where the GPU cannot draw into the buffers, read back and copied by the processor;
  // what it costs is said once, after 240 frames)
  if (m_copy && m_ring.BackIndex() >= 0)
  {
    const auto start = std::chrono::steady_clock::now();
    std::string failed;
    if (!CopyOut(static_cast<unsigned int>(m_ring.BackIndex()), failed))
      CLog::Log(LOGERROR, "COwnScanout: a frame could not be copied into its buffer: {}", failed);
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    m_copyMs += ms;
    m_copyMaxMs = std::max(m_copyMaxMs, ms);
    if (++m_copies == 240)
      CLog::Log(LOGINFO,
                "3D output: the frames of the frame-packed mode are read back and copied by the "
                "processor into the buffer that goes to the screen: {:.2f} ms a frame on average, "
                "{:.2f} ms at most, over 240 frames of {}x{} ({}, {})",
                m_copyMs / 240.0, m_copyMaxMs, m_width, m_height, FourCC(m_format),
                m_readBgra ? "read as BGRA" : "read as RGBA, red and blue exchanged");
  }
  else if (m_frameFramebuffer && m_ring.BackIndex() >= 0)
    FlipBlit(m_frameFramebuffer, m_buffers[m_ring.BackIndex()].framebuffer, m_width, m_height);
  if (finish)
    glFinish();
  else
    glFlush();
  // A frame swapped with no buffer chosen for it was drawn into the one bound before, which Kodi
  // holds: that one is locked again for the commit (LockFront()), as a flip to the same buffer
  if (!m_ring.Swap())
    CLog::Log(LOGDEBUG, "COwnScanout: a frame was swapped with no buffer chosen for it: the one "
                        "locked last goes out again");
  return true;
}

bool COwnScanout::BindBack()
{
  const int index = m_ring.Back();
  if (index < 0)
    return false;
  // (flipping on the GPU: the frame is drawn into the framebuffer that stands for the window; the
  // buffer chosen here is the one it is flipped into)
  const unsigned int framebuffer =
      m_frameFramebuffer ? m_frameFramebuffer : m_buffers[index].framebuffer;
  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  KODI::RENDERING::SetOutputFramebuffer(framebuffer);
  return true;
}

void COwnScanout::UnbindAll()
{
  KODI::RENDERING::SetOutputFramebuffer(0);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
}
