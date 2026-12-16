/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "OwnScanout.h"

#include "FramePackedOwn.h"
#include "drm/DRMFramebuffer.h"
#include "drm/DRMStereo.h"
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
#include <xf86drmMode.h>

#include "system_gl.h"

// (Hades, 2.0: EXT_texture_norm16, where the headers of GLES lack it)
#ifndef GL_RGBA16_EXT
#define GL_RGBA16_EXT 0x805B
#endif

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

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
// Hades (2.0): 12-bit codes for the buffers of 16-bit components (IsUnorm16()), which neither a
// buffer of 10 bits nor one of 8 keeps (each comes back as another after round(code * 1023 / 4095)
// and round(value * 4095 / 1023), or the same with 255); read back as 16-bit values, round(value *
// 4095 / 65535) gives each one as it was written
constexpr unsigned int PROBE_CODES12[4][3] = {
    {1, 2, 3}, {2049, 2051, 4093}, {4094, 1, 2049}, {3, 4094, 2051}};

// The clear colour of a probe pixel, in the depth of the buffer (12: a buffer of 16-bit components,
// with 12-bit codes)
void ProbeColour(int pixel, int bits)
{
  if (bits == 12)
    glClearColor(PROBE_CODES12[pixel][0] / 4095.0f, PROBE_CODES12[pixel][1] / 4095.0f,
                 PROBE_CODES12[pixel][2] / 4095.0f, 1.0f);
  else if (bits == 16)
    glClearColor(PROBE_FLOATS[pixel][0], PROBE_FLOATS[pixel][1], PROBE_FLOATS[pixel][2], 1.0f);
  else if (bits == 8)
    glClearColor(PROBE_BYTES[pixel][0] / 255.0f, PROBE_BYTES[pixel][1] / 255.0f,
                 PROBE_BYTES[pixel][2] / 255.0f, 1.0f);
  else
    glClearColor(PROBE_CODES[pixel][0] / 1023.0f, PROBE_CODES[pixel][1] / 1023.0f,
                 PROBE_CODES[pixel][2] / 1023.0f, 1.0f);
}

// (Hades) A row of 4-byte pixels written into a buffer that may be memory of the card through a
// write-combined mapping (a dumb buffer of nvidia-drm: drm_gem_mmap_obj(), its range reserved
// write-combined by ioremap_wc() in nvidia-drm-gem-nvkms-memory.c): never read, written front to
// back in whole 16-byte stores that bypass the caches (streaming stores), which the processor
// combines into whole lines of 64 bytes for the bus. Red and blue exchanged where \p swap, four
// pixels at a time. The same bytes as a pixel-by-pixel copy. The caller fences (StoresDone()).
void WriteRow(uint8_t* to, const uint8_t* from, size_t bytes, bool swap)
{
  size_t i = 0;
#if defined(__SSE2__)
  if ((reinterpret_cast<uintptr_t>(to) & 15) == 0)
  {
    const __m128i greenAlpha = _mm_set1_epi32(static_cast<int>(0xff00ff00u));
    const __m128i low = _mm_set1_epi32(0xff);
    for (; i + 16 <= bytes; i += 16)
    {
      __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(from + i));
      if (swap)
        // (the bytes R, G, B, A of a pixel are the 32 bits 0xAABBGGRR: B and R change places)
        v = _mm_or_si128(_mm_and_si128(v, greenAlpha),
                         _mm_or_si128(_mm_and_si128(_mm_srli_epi32(v, 16), low),
                                      _mm_slli_epi32(_mm_and_si128(v, low), 16)));
      _mm_stream_si128(reinterpret_cast<__m128i*>(to + i), v);
    }
  }
#endif
  if (!swap)
  {
    std::memcpy(to + i, from + i, bytes - i);
    return;
  }
  for (; i + 4 <= bytes; i += 4)
  {
    const uint8_t pixel[4] = {from[i + 2], from[i + 1], from[i], from[i + 3]};
    std::memcpy(to + i, pixel, 4);
  }
}

// (Hades) What EGL says of buffers of DRM_FORMAT_MOD_LINEAR of a format
// (EGL_EXT_image_dma_buf_import_modifiers): whether it draws into them or only samples them
// ("external only"), for kodi.log where GL cannot draw into a dumb buffer; empty where it cannot
// be asked
std::string LinearSaid(EGLDisplay display, uint32_t format)
{
  if (!HasEGLExtension(display, "EGL_EXT_image_dma_buf_import_modifiers"))
    return {};
  const auto query = reinterpret_cast<PFNEGLQUERYDMABUFMODIFIERSEXTPROC>(
      eglGetProcAddress("eglQueryDmaBufModifiersEXT"));
  EGLint count = 0;
  if (!query || !query(display, static_cast<EGLint>(format), 0, nullptr, nullptr, &count) ||
      count <= 0)
    return {};
  std::vector<EGLuint64KHR> modifiers(static_cast<size_t>(count));
  std::vector<EGLBoolean> externalOnly(static_cast<size_t>(count));
  if (!query(display, static_cast<EGLint>(format), count, modifiers.data(), externalOnly.data(),
             &count))
    return {};
  for (EGLint i = 0; i < count && i < static_cast<EGLint>(modifiers.size()); ++i)
    if (modifiers[i] == DRM_FORMAT_MOD_LINEAR)
      return externalOnly[i]
                 ? "EGL lists DRM_FORMAT_MOD_LINEAR of " + FourCC(format) +
                       " as external only: it samples such a buffer, and draws into "
                       "none"
                 : "EGL lists DRM_FORMAT_MOD_LINEAR of " + FourCC(format) + " as one it draws into";
  return "EGL does not list DRM_FORMAT_MOD_LINEAR among the modifiers of " + FourCC(format);
}

// (Hades) The streaming stores of WriteRow() reach memory before what follows them
void StoresDone()
{
#if defined(__SSE2__)
  _mm_sfence();
#endif
}

// (Hades) A dumb buffer made opaque black (as the probe of a buffer drawn into leaves it), in
// streaming stores as WriteRow() writes
void FillBlack(uint8_t* map, size_t size)
{
  size_t i = 0;
#if defined(__SSE2__)
  if ((reinterpret_cast<uintptr_t>(map) & 15) == 0)
  {
    const __m128i black = _mm_set1_epi32(static_cast<int>(0xff000000u));
    for (; i + 16 <= size; i += 16)
      _mm_stream_si128(reinterpret_cast<__m128i*>(map + i), black);
  }
#endif
  const uint32_t black = 0xff000000u;
  for (; i + 4 <= size; i += 4)
    std::memcpy(map + i, &black, 4);
  StoresDone();
}

// (Hades) The bands of lines that the copy of the processor reads back one by one (CopyOut()):
// while the processor writes one, the GPU sends the next
constexpr int COPY_BANDS = 8;

// (Hades) The side of the small buffer of GBM that stands for a dumb one in Kodi's queue
// (OwnScanout.h): it is never drawn into or shown
constexpr uint32_t STAND_IN_SIZE = 64;

// (Hades) The framebuffer of a dumb buffer, which is the user data of the small buffer of GBM that
// stands for it, goes with that buffer (gbm_bo_destroy()), as CDRMUtils' framebuffers of GBM's
// buffers go with theirs; the dumb buffer itself is the COwnScanout's to destroy
void DumbFramebufferGone(gbm_bo* bo, void* data)
{
  auto* fb = static_cast<drm_fb*>(data);
  const int fd = gbm_device_get_fd(gbm_bo_get_device(bo));
  if (fb->opaque_fb_id > 0)
    drmModeRmFB(fd, fb->opaque_fb_id);
  if (fb->fb_id > 0)
    drmModeRmFB(fd, fb->fb_id);
  delete fb;
}

// (Hades) A dumb buffer of the driver, of 32 bits a pixel, made on the DRM file of the GBM device,
// with no part of GBM in it (NVIDIA's GBM imports none: "Invalid argument", issue #33): its
// framebuffer made of its handle, with DRM_FORMAT_MOD_LINEAR said (nvidia-drm-fb.c,
// nv_drm_framebuffer_get_frame_packed_surfaces(), takes a frame-packed frame only from such a one),
// and a small buffer of GBM, whose user data is that framebuffer, to stand for it in Kodi's queue
// (CDRMUtils::DrmFbGetFromBo() gives the user data first). Its pitch is the driver's
// (DRM_IOCTL_MODE_CREATE_DUMB). What was made stays in \p handle and \p standIn for the caller to
// destroy, also where a later step fails.
bool MakeDumb(gbm_device* device,
              int drmFd,
              int width,
              int height,
              uint32_t format,
              uint32_t& handle,
              uint32_t& pitch,
              gbm_bo*& standIn,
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
    return false;
  }
  handle = create.handle;
  pitch = create.pitch;
  if (pitch < static_cast<uint32_t>(width) * 4 ||
      create.size < static_cast<uint64_t>(pitch) * static_cast<uint64_t>(height))
  {
    failed = "the driver made a dumb buffer too small for " + std::to_string(width) + "x" +
             std::to_string(height) + " (pitch " + std::to_string(pitch) + ", " +
             std::to_string(create.size) + " bytes)";
    return false;
  }

  uint32_t handles[4] = {handle, 0, 0, 0};
  uint32_t pitches[4] = {pitch, 0, 0, 0};
  uint32_t offsets[4] = {0, 0, 0, 0};
  uint64_t modifiers[4] = {DRM_FORMAT_MOD_LINEAR, 0, 0, 0};
  uint32_t fbId = 0;
  if (drmModeAddFB2WithModifiers(drmFd, static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                                 format, handles, pitches, offsets, modifiers, &fbId,
                                 DRM_MODE_FB_MODIFIERS) != 0)
  {
    failed = std::string("the driver made no framebuffer of the dumb buffer (") +
             std::strerror(errno) + ")";
    return false;
  }

  standIn = gbm_bo_create(device, STAND_IN_SIZE, STAND_IN_SIZE, format, GBM_BO_USE_RENDERING);
  if (!standIn)
    standIn = gbm_bo_create(device, STAND_IN_SIZE, STAND_IN_SIZE, format,
                            GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
  if (!standIn)
  {
    failed = std::string("GBM could not make the small buffer that stands for the dumb one in "
                         "Kodi's queue (") +
             std::strerror(errno) + ")";
    drmModeRmFB(drmFd, fbId);
    return false;
  }
  auto* fb = new drm_fb;
  fb->bo = standIn;
  fb->fb_id = fbId;
  fb->format = format;
  fb->own = drm_fb::Own{handle, static_cast<uint32_t>(width), static_cast<uint32_t>(height), pitch,
                        DRM_FORMAT_MOD_LINEAR};
  gbm_bo_set_user_data(standIn, fb, DumbFramebufferGone);
  return true;
}

// (Hades) A dumb buffer, mapped for the processor (nvidia-drm maps video memory write-combined:
// drm_gem_mmap_obj())
uint8_t* MapDumb(int drmFd, uint32_t handle, size_t size, std::string& failed)
{
  drm_mode_map_dumb map{};
  map.handle = handle;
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
    // (Hades, 2.0: DeepRgb.h)
    case DRM_FORMAT_ABGR16161616:
    case DRM_FORMAT_XBGR16161616:
      return 16;
    default:
      return 0;
  }
}

bool COwnScanout::IsFloat(uint32_t format)
{
  return format == DRM_FORMAT_ABGR16161616F || format == DRM_FORMAT_XBGR16161616F;
}

bool COwnScanout::IsUnorm16(uint32_t format)
{
  return format == DRM_FORMAT_ABGR16161616 || format == DRM_FORMAT_XBGR16161616;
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
  for (int r = 0; r < height; ++r)
  {
    // (row 0 of what glReadPixels() gives is the bottom row of the picture; the buffer may be
    // memory of the card, written through a write-combined mapping: WriteRow())
    const uint8_t* from = rows + static_cast<size_t>(r) * rowBytes;
    uint8_t* to = target + static_cast<size_t>(height - 1 - r) * pitch;
    WriteRow(to, from, rowBytes, swap);
  }
  StoresDone();
  return true;
}

bool COwnScanout::RowHolds(
    const uint8_t* row, uint32_t format, bool probe, const char* where, std::string& failed)
{
  const std::optional<bool> bgra = MemoryIsBgra(format);
  if (!bgra || !row)
  {
    failed = "the format " + FourCC(format) + " is not one of 8 bits";
    return false;
  }
  for (int pixel = 0; pixel < 4; ++pixel)
    for (int c = 0; c < 3; ++c)
    {
      // (the bytes of a pixel as the format lays them: B, G, R, A or R, G, B, A)
      const unsigned int value = row[pixel * 4 + (*bgra ? 2 - c : c)];
      const unsigned int expected = probe ? PROBE_BYTES[pixel][c] : 0;
      if (value != expected)
      {
        char text[200];
        snprintf(text, sizeof(text),
                 "the buffer did not hold the values written (%u for %u in its %s row, pixel %d "
                 "component %d)",
                 value, expected, where, pixel, c);
        failed = text;
        return false;
      }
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

void COwnScanout::EyesBlit(
    unsigned int source, unsigned int target, int width, int frameHeight, const EyeRows& eyes)
{
  GLint draw = 0, read = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
  glDisable(GL_SCISSOR_TEST);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
  // (GL's row 0 of the frame is its bottom line. The left eye, its top eye lines, from GL's rows
  // frameHeight - eye to frameHeight - 1, into rows eye - 1 down to 0; the right eye, its bottom
  // eye lines, from GL's rows 0 to eye - 1, into rows bufferRight + eye - 1 down to bufferRight.
  // NEAREST and 1:1: each value is copied as it is)
  glBlitFramebuffer(0, frameHeight - eyes.eye, width, frameHeight, 0, eyes.eye, width, 0,
                    GL_COLOR_BUFFER_BIT, GL_NEAREST);
  glBlitFramebuffer(0, 0, width, eyes.eye, 0, eyes.bufferRight + eyes.eye, width, eyes.bufferRight,
                    GL_COLOR_BUFFER_BIT, GL_NEAREST);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(draw));
  glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read));
  if (scissor)
    glEnable(GL_SCISSOR_TEST);
}

bool COwnScanout::EyesProbe(unsigned int frame,
                            unsigned int target,
                            int width,
                            int frameHeight,
                            const EyeRows& eyes,
                            std::string& failed,
                            int bits)
{
  if (eyes.eye <= 0 || eyes.frameRight < eyes.eye || eyes.frameRight + eyes.eye != frameHeight ||
      eyes.bufferRight < eyes.eye || width < 4)
  {
    failed = "the lines of the eyes do not fit the frame";
    return false;
  }
  if (!FP_OWN::EyesBits(bits))
  {
    failed = "the eyes are checked in buffers of 8 or 10 bits only";
    return false;
  }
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

  // The first and the last line of each eye of the frame (GL's rows), and the row of the buffer
  // where each has to come out
  struct Line
  {
    int frameRow;
    int bufferRow;
    const char* name;
  };
  const Line lines[4] = {{frameHeight - 1, 0, "the first line of the left eye"},
                         {frameHeight - eyes.eye, eyes.eye - 1, "the last line of the left eye"},
                         {eyes.eye - 1, eyes.bufferRight, "the first line of the right eye"},
                         {0, eyes.bufferRight + eyes.eye - 1, "the last line of the right eye"}};

  // Black in both, then four pixels in each of those lines, of values that differ from line to
  // line (a line that came out in the place of another is seen), in the depth of the buffers (10
  // bits: codes that 8 bits do not keep, so that a buffer that kept fewer is seen too)
  glDisable(GL_SCISSOR_TEST);
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  glBindFramebuffer(GL_FRAMEBUFFER, target);
  glClear(GL_COLOR_BUFFER_BIT);
  glBindFramebuffer(GL_FRAMEBUFFER, frame);
  glClear(GL_COLOR_BUFFER_BIT);
  glEnable(GL_SCISSOR_TEST);
  for (int l = 0; l < 4; ++l)
    for (int pixel = 0; pixel < 4; ++pixel)
    {
      glScissor(pixel, lines[l].frameRow, 1, 1);
      ProbeColour((pixel + l) % 4, bits);
      glClear(GL_COLOR_BUFFER_BIT);
    }
  glDisable(GL_SCISSOR_TEST);

  EyesBlit(frame, target, width, frameHeight, eyes);
  const GLenum blitError = glGetError();

  bool same = true;
  char text[240] = "";
  if (blitError != GL_NO_ERROR)
  {
    snprintf(text, sizeof(text), "the GPU could not put the eyes into the buffer (GL error 0x%x)",
             blitError);
    failed = text;
    same = false;
  }
  glBindFramebuffer(GL_READ_FRAMEBUFFER, target);
  for (int l = 0; same && l < 6; ++l)
  {
    // (and two lines that stay black: the first one between the eyes, and the one before the
    // right eye)
    const int row = l < 4 ? lines[l].bufferRow : (l == 4 ? eyes.eye : eyes.bufferRight - 1);
    // (8 bits read as bytes; 10 bits as packed words, which OpenGL ES reads of RGB10_A2 alone)
    unsigned int got[4][3]{};
    if (bits == 10)
    {
      GLuint packed[4]{};
      glReadPixels(0, row, 4, 1, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, packed);
      for (int pixel = 0; pixel < 4; ++pixel)
        for (int c = 0; c < 3; ++c)
          got[pixel][c] = (packed[pixel] >> (10 * c)) & 0x3ff;
    }
    else
    {
      uint8_t bytes[16]{};
      glReadPixels(0, row, 4, 1, GL_RGBA, GL_UNSIGNED_BYTE, bytes);
      for (int pixel = 0; pixel < 4; ++pixel)
        for (int c = 0; c < 3; ++c)
          got[pixel][c] = bytes[pixel * 4 + c];
    }
    if (glGetError() != GL_NO_ERROR)
    {
      failed = bits == 10 ? "the buffer cannot be read back as 10-bit values"
                          : "the buffer cannot be read back as 8-bit values";
      same = false;
      break;
    }
    for (int pixel = 0; same && pixel < 4; ++pixel)
      for (int c = 0; c < 3; ++c)
      {
        const unsigned int expected =
            l < 4 ? (bits == 10 ? PROBE_CODES : PROBE_BYTES)[(pixel + l) % 4][c] : 0;
        if (got[pixel][c] != expected)
        {
          snprintf(text, sizeof(text),
                   "the GPU's eyes of a frame did not give the values written (%u for %u in row %d "
                   "of the buffer, %s, pixel %d component %d)",
                   got[pixel][c], expected, row, l < 4 ? lines[l].name : "a line between the eyes",
                   pixel, c);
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
  glBindFramebuffer(GL_FRAMEBUFFER, frame);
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
      else if (bits == 12)
      {
        // (Hades, 2.0: 16-bit components, read as such: EXT_texture_norm16)
        uint16_t values[4]{};
        glReadPixels(pixel, row, 1, 1, GL_RGBA, GL_UNSIGNED_SHORT, values);
        if (glGetError() != GL_NO_ERROR)
        {
          failed = "the buffer cannot be read back as 16-bit values";
          same = false;
          break;
        }
        for (int c = 0; c < 3; ++c)
        {
          value[c] = static_cast<double>(std::lround(values[c] * 4095.0 / 65535.0));
          expected[c] = pass == 0 ? PROBE_CODES12[pixel][c] : 0.0;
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
  else if (bits == 12)
  {
    // Hades (2.0): 16-bit components, read as such (EXT_texture_norm16), and the 12-bit codes
    // that they stand for compared
    uint16_t values[16]{};
    glReadPixels(0, 0, 4, 1, GL_RGBA, GL_UNSIGNED_SHORT, values);
    if (glGetError() != GL_NO_ERROR)
    {
      failed = "the buffer cannot be read back as 16-bit values";
      same = false;
    }
    for (int pixel = 0; same && pixel < 4; ++pixel)
      for (int c = 0; c < 3; ++c)
      {
        const auto code =
            static_cast<unsigned int>(std::lround(values[pixel * 4 + c] * 4095.0 / 65535.0));
        if (code != PROBE_CODES12[pixel][c])
        {
          snprintf(text, sizeof(text),
                   "a 12-bit value did not come back as it was written (%u for %u, pixel %d "
                   "component %d; %d bits of red)",
                   code, PROBE_CODES12[pixel][c], pixel, c, redBits);
          failed = text;
          same = false;
          break;
        }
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
                                                 int drmFd,
                                                 const STEREO::Mode* framePacked)
{
  if (!Supported(format))
  {
    failed = "the format " + FourCC(format) + " is not one of 8, 10 or 16 bits or of half floats";
    return nullptr;
  }
  const int bits = Bits(format);
  // (Hades, 2.0: those of 16-bit components are checked with 12-bit codes, and GL draws into them
  // only with EXT_texture_norm16)
  const int probeBits = IsUnorm16(format) ? 12 : bits;
  if (IsUnorm16(format) && !HasGLExtension("GL_EXT_texture_norm16"))
  {
    failed = "GL cannot draw into buffers of 16-bit components (no GL_EXT_texture_norm16)";
    return nullptr;
  }
  std::shared_ptr<COwnScanout> own(new COwnScanout());
  own->m_display = display;
  own->m_width = width;
  own->m_height = height;
  own->m_bufferHeight = height;
  own->m_format = format;

  own->m_memory = memory;
  if (memory == Memory::DUMB && (drmFd < 0 || !flipOnGpu || bits != 8 || !MemoryIsBgra(format)))
  {
    failed = "dumb buffers are made only of 8 bits, with the DRM file, flipped by the GPU or "
             "copied (the format " +
             FourCC(format) + ")";
    return nullptr;
  }

  // (Hades: block-linear buffers of a frame-packed mode, taller than the frame by the block rows
  // that the right eye begins on; only the block-linear modifiers of NVIDIA that the plane offers)
  std::vector<uint64_t> blockLinear;
  if (memory == Memory::GBM_EYES)
  {
    const auto rows = framePacked ? STEREO::ScanoutHeight(*framePacked) : 0;
    // (Hades, 1.3: of 8 or 10 bits, 4 bytes a pixel: FP_OWN::EyesBits())
    if (!framePacked || !flipOnGpu || !FP_OWN::EyesBits(bits) || rows != height ||
        STEREO::BlockLinearBufferHeight(*framePacked) <= height)
    {
      failed = "block-linear buffers of a frame-packed mode are made only of 8 or 10 bits, for "
               "the frame of the mode, flipped by the GPU";
      return nullptr;
    }
    for (uint64_t modifier : modifiers)
      if (STEREO::IsNvidiaBlockLinear(modifier))
        blockLinear.push_back(modifier);
    if (blockLinear.empty())
    {
      failed = "the plane takes no uncompressed block-linear modifier of NVIDIA";
      return nullptr;
    }
    own->m_bufferHeight = STEREO::BlockLinearBufferHeight(*framePacked);
  }
  const int bufferHeight = own->m_bufferHeight;

  if (memory == Memory::DUMB)
  {
    own->m_drmFd = drmFd;
    own->m_modifier = DRM_FORMAT_MOD_LINEAR;
  }

  for (unsigned int i = 0; i < BUFFERS; ++i)
  {
    own->m_buffers.emplace_back();
    Buffer& buffer = own->m_buffers.back();
    // (Hades: the driver's dumb buffers, without GBM: MakeDumb(); each mapped, black, and imported
    // into EGL where it takes them, or copied into by the processor: below)
    if (memory == Memory::DUMB)
    {
      if (!MakeDumb(device, drmFd, width, height, format, buffer.dumbHandle, buffer.pitch,
                    buffer.bo, failed))
        return nullptr;
      buffer.mapSize = static_cast<size_t>(buffer.pitch) * static_cast<size_t>(height);
      buffer.map = MapDumb(drmFd, buffer.dumbHandle, buffer.mapSize, failed);
      if (!buffer.map)
      {
        buffer.mapSize = 0;
        return nullptr;
      }
      // (opaque black, as the probe of a buffer drawn into leaves it)
      FillBlack(buffer.map, buffer.mapSize);
      if (own->m_copy)
        continue;
      std::string drawFailed;
      int fd = -1;
      if (drmPrimeHandleToFD(drmFd, buffer.dumbHandle, DRM_CLOEXEC | DRM_RDWR, &fd) != 0 || fd < 0)
        drawFailed = std::string("the dumb buffer has no dma-buf (") + std::strerror(errno) + ")";
      else
      {
        OwnDmaBuf dmabuf;
        dmabuf.fourcc = format;
        dmabuf.width = width;
        dmabuf.height = height;
        dmabuf.planes = 1;
        dmabuf.fd[0] = fd;
        dmabuf.pitch[0] = buffer.pitch;
        dmabuf.modifier = DRM_FORMAT_MOD_LINEAR;
        dmabuf.hasModifier = true;
        buffer.image = ImportDmaBuf(display, dmabuf, drawFailed);
        // (EGL keeps what it needs of the buffer: the descriptor is closed after the import)
        close(fd);
      }
      if (buffer.image == EGL_NO_IMAGE_KHR ||
          !MakeTarget(buffer.image, buffer.renderbuffer, buffer.framebuffer, drawFailed) ||
          !Probe(buffer.framebuffer, probeBits, drawFailed))
      {
        own->m_copy = true;
        own->m_copyReason = drawFailed;
        // (Hades, 1.2.3: and what EGL says of such buffers, where it says it)
        const std::string said = LinearSaid(display, format);
        if (!said.empty())
          own->m_copyReason += "; " + said;
      }
      continue;
    }
#if defined(HAS_GBM_MODIFIERS)
    // (Hades: the block-linear ones alone for Memory::GBM_EYES, and nothing else: a buffer made
    // without them would be of a layout that the right eye cannot be found in)
    const std::vector<uint64_t>& asked = memory == Memory::GBM_EYES ? blockLinear : modifiers;
    if (!buffer.bo && !asked.empty())
      buffer.bo = gbm_bo_create_with_modifiers2(device, width, bufferHeight, format, asked.data(),
                                                static_cast<unsigned int>(asked.size()),
                                                GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
#endif
    // (Hades: buffers whose lines have to lie one after another, a frame-packed mode of
    // nvidia-drm, say so where they are made without modifiers)
    if (!buffer.bo && memory != Memory::GBM_EYES)
      buffer.bo = gbm_bo_create(device, width, height, format,
                                GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING |
                                    (linear ? static_cast<uint32_t>(GBM_BO_USE_LINEAR) : 0u));
    if (!buffer.bo)
    {
      failed = "GBM could not allocate a " + std::to_string(width) + "x" +
               std::to_string(bufferHeight) + " buffer of " + FourCC(format) +
               (memory == Memory::GBM_EYES ? " (block-linear)" : "") +
               " for scanout and rendering (" + std::strerror(errno) + ")";
      return nullptr;
    }

#if defined(HAS_GBM_MODIFIERS)
    // (Hades: where the right eye begins in it, by its modifier and pitch; the same in each)
    if (memory == Memory::GBM_EYES)
    {
      const uint64_t modifier = gbm_bo_get_modifier(buffer.bo);
      const uint32_t pitch = gbm_bo_get_stride_for_plane(buffer.bo, 0);
      const uint32_t right = STEREO::BlockLinearRightEyeRow(*framePacked, modifier, pitch,
                                                            STEREO::NVKMS_SURFACE_OFFSET_ALIGNMENT);
      const EyeRows eyes{framePacked->vdisplay, framePacked->vtotal, static_cast<int>(right)};
      if (gbm_bo_get_plane_count(buffer.bo) != 1 || right == 0 ||
          static_cast<int>(right) + eyes.eye > bufferHeight ||
          (i > 0 && (eyes.bufferRight != own->m_eyes.bufferRight)))
      {
        char hex[24];
        snprintf(hex, sizeof(hex), "%llx", static_cast<unsigned long long>(modifier));
        failed = std::string("GBM made a buffer (modifier 0x") + hex + ", pitch " +
                 std::to_string(pitch) + ", " + std::to_string(gbm_bo_get_plane_count(buffer.bo)) +
                 " planes) that the right eye of the mode cannot begin a block row of";
        return nullptr;
      }
      own->m_eyes = eyes;
    }
#else
    if (memory == Memory::GBM_EYES)
    {
      failed = "the layout of a buffer cannot be asked (GBM without modifiers)";
      return nullptr;
    }
#endif

    OwnDmaBuf dmabuf;
    dmabuf.fourcc = format;
    dmabuf.width = width;
    dmabuf.height = bufferHeight;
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
    std::string drawFailed;
    buffer.image = ImportDmaBuf(display, dmabuf, drawFailed);
    close(fd);
    const bool drawn =
        buffer.image != EGL_NO_IMAGE_KHR &&
        MakeTarget(buffer.image, buffer.renderbuffer, buffer.framebuffer, drawFailed) &&
        Probe(buffer.framebuffer, probeBits, drawFailed);
    if (!drawn)
    {
      failed = drawFailed;
      return nullptr;
    }
  }

  // (Hades) Dumb buffers that EGL cannot draw into are written by the processor from the frame
  // read back (CopyOut()); the EGL images and framebuffers made of some of them are given back, so
  // that every frame goes the same way
  if (own->m_copy)
  {
    own->ReleaseTargets();
    own->m_readBgra = *MemoryIsBgra(format) && HasGLExtension("GL_EXT_read_format_bgra");
  }

  if (flipOnGpu)
  {
    // Where the frame is drawn, upright, in the format of the buffers (RGBA8, RGB10_A2, RGBA16F or,
    // Hades 2.0, RGBA16)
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
                          IsUnorm16(format) ? GL_RGBA16_EXT
                          : bits == 16      ? GL_RGBA16F
                                            : (bits == 8 ? GL_RGBA8 : GL_RGB10_A2),
                          width, height);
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
    // (Hades: dumb buffers that EGL took: that the GPU writes them where the display engine reads
    // them, through their mappings; where it does not, the processor copies the frames into them)
    if (!own->m_copy && memory == Memory::DUMB)
    {
      std::string layout;
      if (!FlipProbe(fb, own->m_buffers.front().framebuffer, width, height, probeBits, layout) ||
          !own->DumbLayoutProbe(layout))
      {
        own->ReleaseTargets();
        own->m_copy = true;
        own->m_copyReason = "EGL imported them, but " + layout;
        own->m_readBgra = *MemoryIsBgra(format) && HasGLExtension("GL_EXT_read_format_bgra");
      }
      else
        return own;
    }
    // (Hades: the eyes of a frame-packed frame put by the GPU into each block-linear buffer)
    if (memory == Memory::GBM_EYES)
    {
      for (const Buffer& buffer : own->m_buffers)
        if (!EyesProbe(fb, buffer.framebuffer, width, height, own->m_eyes, failed, bits))
          return nullptr;
      return own;
    }
    // (Hades: or the copy of the processor, where the frames go that way: through pixel buffers,
    // a band at a time, where GL gives them, checked with the rest)
    if (own->m_copy)
      own->MakePackBuffers();
    if (own->m_copy
            ? !own->CopyProbe(failed)
            : !FlipProbe(fb, own->m_buffers.front().framebuffer, width, height, probeBits, failed))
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

void COwnScanout::MakePackBuffers()
{
  ReleasePackBuffers();
  if (m_width <= 0 || m_height < COPY_BANDS)
    return;
  GLint packBuffer = 0;
  glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &packBuffer);
  while (glGetError() != GL_NO_ERROR)
  {
  }
  // (bands of about the same number of lines, from GL's row 0, the bottom line of the frame)
  const size_t rowBytes = static_cast<size_t>(m_width) * 4;
  for (int b = 0; b < COPY_BANDS; ++b)
  {
    const int first = m_height * b / COPY_BANDS;
    const int end = m_height * (b + 1) / COPY_BANDS;
    GLuint buffer = 0;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer);
    // (read by the processor once per frame: GL_STREAM_READ)
    glBufferData(GL_PIXEL_PACK_BUFFER, static_cast<GLsizeiptr>(rowBytes * (end - first)), nullptr,
                 GL_STREAM_READ);
    m_packBuffers.push_back(buffer);
    m_bands.emplace_back(first, end);
  }
  glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(packBuffer));
  if (glGetError() != GL_NO_ERROR)
  {
    CLog::Log(LOGINFO, "COwnScanout: GL gave no pixel buffers for the copy of the frames: the "
                       "frames are read back at once");
    ReleasePackBuffers();
  }
}

void COwnScanout::ReleasePackBuffers()
{
  if (!m_packBuffers.empty())
    glDeleteBuffers(static_cast<GLsizei>(m_packBuffers.size()), m_packBuffers.data());
  m_packBuffers.clear();
  m_bands.clear();
}

bool COwnScanout::CopyOutInBands(
    uint8_t* target, uint32_t pitch, std::string& failed, double& readMs, double& writeMs)
{
  using clock = std::chrono::steady_clock;
  const size_t rowBytes = static_cast<size_t>(m_width) * 4;
  const GLenum format = m_readBgra ? GL_BGRA_EXT : GL_RGBA;
  std::vector<GLsync> fences(m_packBuffers.size(), nullptr);
  bool ok = true;
  // Every band asked of the GPU first, each with a fence of its own...
  for (size_t b = 0; b < m_packBuffers.size(); ++b)
  {
    glBindBuffer(GL_PIXEL_PACK_BUFFER, m_packBuffers[b]);
    glReadPixels(0, m_bands[b].first, m_width, m_bands[b].second - m_bands[b].first, format,
                 GL_UNSIGNED_BYTE, nullptr);
    fences[b] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    if (glGetError() != GL_NO_ERROR || !fences[b])
    {
      failed = "a band of the frame could not be asked of the GPU";
      ok = false;
      break;
    }
  }
  glFlush();
  // ...then each one written by the processor as soon as it is there, while the GPU sends the next
  for (size_t b = 0; ok && b < m_packBuffers.size(); ++b)
  {
    const auto waited = clock::now();
    // (a second at most: a GPU that sends nothing in a second is not waited for any longer)
    const GLenum status = glClientWaitSync(fences[b], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, m_packBuffers[b]);
    const int lines = m_bands[b].second - m_bands[b].first;
    const auto* rows = static_cast<const uint8_t*>(
        status == GL_ALREADY_SIGNALED || status == GL_CONDITION_SATISFIED
            ? glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, static_cast<GLsizeiptr>(rowBytes * lines),
                               GL_MAP_READ_BIT)
            : nullptr);
    const auto mapped = clock::now();
    readMs += std::chrono::duration<double, std::milli>(mapped - waited).count();
    if (!rows)
    {
      failed = status == GL_TIMEOUT_EXPIRED || status == GL_WAIT_FAILED
                   ? "the GPU did not send a band of the frame within a second"
                   : "a band of the frame could not be mapped";
      ok = false;
      break;
    }
    // (GL's rows first to end - 1 of the band are the lines height - end to height - first - 1 of
    // the buffer, from its top line)
    ok = CopyRowsFlipped(rows, m_width, lines, m_readBgra, m_format,
                         target + static_cast<size_t>(m_height - m_bands[b].second) * pitch, pitch);
    glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
    writeMs += std::chrono::duration<double, std::milli>(clock::now() - mapped).count();
    if (!ok)
      failed = "the frame does not fit the buffer";
  }
  for (GLsync fence : fences)
    if (fence)
      glDeleteSync(fence);
  return ok;
}

bool COwnScanout::MeasureCopy(int frames, double& ms)
{
  ms = 0.0;
  if (!m_copy || frames <= 0 || m_buffers.empty())
    return false;
  GLint draw = 0;
  GLfloat clear[4]{};
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
  const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
  glDisable(GL_SCISSOR_TEST);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_frameFramebuffer);
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  bool ok = true;
  for (int i = 0; ok && i < frames; ++i)
  {
    // (a frame drawn, then read back and copied as Swap() does)
    glClear(GL_COLOR_BUFFER_BIT);
    const auto start = std::chrono::steady_clock::now();
    std::string failed;
    ok = CopyOut(0, failed);
    ms +=
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  }
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(draw));
  glClearColor(clear[0], clear[1], clear[2], clear[3]);
  if (scissor)
    glEnable(GL_SCISSOR_TEST);
  ms /= frames;
  return ok;
}

bool COwnScanout::CopyOut(unsigned int index, std::string& failed, double* readMs, double* writeMs)
{
  if (index >= m_buffers.size() || !m_buffers[index].map || !m_frameFramebuffer)
  {
    failed = "there is no buffer to copy the frame into";
    return false;
  }
  // (Hades: through the pixel buffers, a band at a time; where a step of GL fails there, the
  // frame is read back at once as before, and so are the frames after it)
  if (!m_packBuffers.empty())
  {
    GLint read = 0, packBuffer = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &packBuffer);
    GLint packAlignment = 4;
    glGetIntegerv(GL_PACK_ALIGNMENT, &packAlignment);
    while (glGetError() != GL_NO_ERROR)
    {
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, m_frameFramebuffer);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    double readTime = 0.0, writeTime = 0.0;
    std::string bandFailed;
    const bool ok = CopyOutInBands(m_buffers[index].map, m_buffers[index].pitch, bandFailed,
                                   readTime, writeTime);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read));
    glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(packBuffer));
    glPixelStorei(GL_PACK_ALIGNMENT, packAlignment);
    if (ok)
    {
      if (readMs)
        *readMs = readTime;
      if (writeMs)
        *writeMs = writeTime;
      return true;
    }
    CLog::Log(LOGWARNING,
              "COwnScanout: the copy of a frame through pixel buffers failed ({}): the frames are "
              "read back at once from now on",
              bandFailed);
    ReleasePackBuffers();
  }
  const auto start = std::chrono::steady_clock::now();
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
  const auto readBack = std::chrono::steady_clock::now();
  const Buffer& buffer = m_buffers[index];
  if (!CopyRowsFlipped(m_rows.data(), m_width, m_height, m_readBgra, m_format, buffer.map,
                       buffer.pitch))
  {
    failed = "the frame does not fit the buffer";
    return false;
  }
  if (readMs)
    *readMs = std::chrono::duration<double, std::milli>(readBack - start).count();
  if (writeMs)
    *writeMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - readBack)
            .count();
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
  // (the bottom row of the frame is the last row of the buffer in memory, the last line that the
  // display shows: it has the pixels, and the first row is black; the bytes of a pixel as the
  // format lays them; as FlipProbe() finds them after the GPU's flip)
  const Buffer& buffer = m_buffers.front();
  std::string wrong;
  if (same && (!RowHolds(buffer.map + static_cast<size_t>(m_height - 1) * buffer.pitch, m_format,
                         true, "last", wrong) ||
               !RowHolds(buffer.map, m_format, false, "first", wrong)))
  {
    failed = "the copy of a frame by the processor: " + wrong;
    same = false;
  }

  // Black, before anything is shown through them
  glBindFramebuffer(GL_FRAMEBUFFER, m_frameFramebuffer);
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  FillBlack(buffer.map, buffer.mapSize);

  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(draw));
  glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read));
  glColorMask(mask[0], mask[1], mask[2], mask[3]);
  glClearColor(clear[0], clear[1], clear[2], clear[3]);
  glScissor(box[0], box[1], box[2], box[3]);
  if (scissor)
    glEnable(GL_SCISSOR_TEST);
  return same;
}

bool COwnScanout::DumbLayoutProbe(std::string& failed)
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
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

  bool same = true;
  for (unsigned int i = 0; same && i < m_buffers.size(); ++i)
  {
    Buffer& buffer = m_buffers[i];
    if (!buffer.map || !buffer.framebuffer)
    {
      failed = "a dumb buffer has no mapping or no framebuffer to draw into";
      same = false;
      break;
    }
    // Black, then the four pixels in the bottom row of the frame, as FlipProbe() draws them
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
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glBindFramebuffer(GL_FRAMEBUFFER, buffer.framebuffer);
    glClear(GL_COLOR_BUFFER_BIT);
    FlipBlit(m_frameFramebuffer, buffer.framebuffer, m_width, m_height);
    // (the GPU's writes reach the memory before the processor reads it)
    glFinish();
    std::string wrong;
    if (!RowHolds(buffer.map + static_cast<size_t>(m_height - 1) * buffer.pitch, m_format, true,
                  "last", wrong) ||
        !RowHolds(buffer.map, m_format, false, "first", wrong))
    {
      failed = "what the GPU drew into dumb buffer " + std::to_string(i + 1) +
               " is not where the display engine reads it at the pitch of the driver (" +
               std::to_string(buffer.pitch) + " bytes): " + wrong;
      same = false;
    }
    // Black, before anything is shown through it
    glBindFramebuffer(GL_FRAMEBUFFER, buffer.framebuffer);
    glClear(GL_COLOR_BUFFER_BIT);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, m_frameFramebuffer);
  glClear(GL_COLOR_BUFFER_BIT);
  glFinish();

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
  ReleasePackBuffers();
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
    // (Hades: the mapping of a dumb buffer)
    if (buffer.map)
      munmap(buffer.map, buffer.mapSize);
    // (the framebuffer of the kernel made for it goes with it: CDRMUtils::DrmFbGetFromBo(); Hades:
    // for a dumb buffer, that of the dumb buffer goes with the small buffer that stands for it,
    // DumbFramebufferGone())
    if (buffer.bo)
      gbm_bo_destroy(buffer.bo);
    // (Hades: and the dumb buffer, after its framebuffer)
    if (buffer.dumbHandle && m_drmFd >= 0)
    {
      drm_mode_destroy_dumb destroy{};
      destroy.handle = buffer.dumbHandle;
      drmIoctl(m_drmFd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
    }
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
  // what it costs is said after 240 frames, and again every 2400 frames, of the frames since)
  if (m_copy && m_ring.BackIndex() >= 0)
  {
    const auto start = std::chrono::steady_clock::now();
    std::string failed;
    double readMs = 0.0, writeMs = 0.0;
    if (!CopyOut(static_cast<unsigned int>(m_ring.BackIndex()), failed, &readMs, &writeMs))
      CLog::Log(LOGERROR, "COwnScanout: a frame could not be copied into its buffer: {}", failed);
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    m_copyMs += ms;
    m_readMs += readMs;
    m_writeMs += writeMs;
    m_copyMaxMs = std::max(m_copyMaxMs, ms);
    ++m_copies;
    const uint64_t told = m_copies <= 240 ? 240 : 2400;
    if (m_copies == 240 || (m_copies > 240 && (m_copies - 240) % 2400 == 0))
    {
      CLog::Log(LOGINFO,
                "3D output: the frames of the frame-packed mode are read back and copied by the "
                "processor into the buffer that goes to the screen: {:.2f} ms a frame on average "
                "({:.2f} ms waiting for the GPU to read it back, {:.2f} ms writing it), {:.2f} ms "
                "at most, over {} frames of {}x{} ({}, {}, {})",
                m_copyMs / told, m_readMs / told, m_writeMs / told, m_copyMaxMs, told, m_width,
                m_height, FourCC(m_format),
                m_readBgra ? "read as BGRA" : "read as RGBA, red and blue exchanged",
                m_packBuffers.empty() ? "read back at once"
                                      : "read back through pixel buffers in " +
                                            std::to_string(m_packBuffers.size()) + " bands");
      m_copyMs = m_readMs = m_writeMs = m_copyMaxMs = 0.0;
    }
  }
  // (Hades: block-linear buffers of a frame-packed mode: each eye where the buffer holds it)
  else if (m_frameFramebuffer && m_ring.BackIndex() >= 0 && m_memory == Memory::GBM_EYES)
    EyesBlit(m_frameFramebuffer, m_buffers[m_ring.BackIndex()].framebuffer, m_width, m_height,
             m_eyes);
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
