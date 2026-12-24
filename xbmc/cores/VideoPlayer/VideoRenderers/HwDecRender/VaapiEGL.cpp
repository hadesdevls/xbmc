/*
 *  Copyright (C) 2007-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VaapiEGL.h"

#include "cores/VideoPlayer/DVDCodecs/Video/VAAPI.h"
#include "utils/EGLUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <iterator>
#include <optional>

#include <drm_fourcc.h>
#include <unistd.h>
#include <va/va_drmcommon.h>

using namespace VAAPI;

namespace
{

constexpr const char* MODIFIERS_EXTENSION = "EGL_EXT_image_dma_buf_import_modifiers";

/*!
 * \brief Hades: one layer of a VA surface exported as DRM PRIME (vaExportSurfaceHandle(), separate
 *        layers of one plane each), as the EGL image of a picture of a given size takes it
 *
 * One description for the probe of the formats (CVaapi2Texture::TestEsh()) and for the import of
 * each picture (CVaapi2Texture::Import()), so that a format is offered where its pictures import.
 * The probe made attributes of its own: of the first layer alone, without the modifier of the
 * surface, and without the layout that the import gives packed 4:2:2. With a driver that exports a
 * layout other than linear, it could fail where the import works, and Kodi was left without its
 * VAAPI renderer, or without 10-bit video in it (RendererVAAPIGLES::Register(),
 * RendererVAAPIGL::Register()); or pass where the import does not.
 */
struct LayerImport
{
  EGLint fourcc = 0;
  EGLint width = 0;
  EGLint height = 0;
  int fd = -1;
  uint32_t offset = 0;
  uint32_t pitch = 0;
  uint64_t modifier = DRM_FORMAT_MOD_INVALID;
};

enum class LayerFault
{
  NONE,
  PLANES, //!< the layer has more than one plane
  OBJECT, //!< its plane names an object that the surface does not have
  LAYERS, //!< the surface has a number of layers that is not imported (one or two are)
};

LayerFault DescribeLayer(const VADRMPRIMESurfaceDescriptor& surface,
                         uint32_t layerNo,
                         EGLint width,
                         EGLint height,
                         LayerImport& out)
{
  auto const& layer = surface.layers[layerNo];
  if (layer.num_planes != 1)
    return LayerFault::PLANES;
  // Driver-supplied object_index is untrusted; reject OOB before indexing (Hades: of the objects
  // that the descriptor can hold, too).
  if (layer.object_index[0] >= surface.num_objects ||
      layer.object_index[0] >= std::size(surface.objects))
    return LayerFault::OBJECT;
  if (surface.num_layers != 1 && surface.num_layers != 2)
    return LayerFault::LAYERS;
  auto const& object = surface.objects[layer.object_index[0]];

  // Single-plane packed formats (YUY2, Y210/Y212/Y216) have one layer, bound to m_y: the DMA-BUF
  // carries Y/Cb/Y/Cr (or wider) interleaved, and the shader (XBMC_Y210 in
  // gles_yuv2rgb_basic.frag) decodes the packed layout. With two, the second is the chroma.
  out.fourcc = static_cast<EGLint>(layer.drm_format);
  out.width = width;
  out.height = height;
  if (surface.num_layers == 2 && layerNo == 1 &&
      (surface.fourcc == VA_FOURCC_NV12 || surface.fourcc == VA_FOURCC_P010 ||
       surface.fourcc == VA_FOURCC_P012 || surface.fourcc == VA_FOURCC_P016))
  {
    // Adjust w/h for 4:2:0 subsampling on UV plane
    out.width = (width + 1) >> 1;
    out.height = (height + 1) >> 1;
  }

  // Mesa Y210 / Y212 / Y216 import quirk: Mesa imports those DRM fourccs
  // as a two-plane internal layout (RG_UNORM16 luma + RGBA16 chroma)
  // whose chroma plane is only reachable via the samplerExternalOES NIR
  // lowering pass. sampler2D sees only the luma plane (RG with B=0 and
  // A=1), losing chroma. Re-import the same DMA-BUF as a flat
  // ABGR16161616 texture at half width so sampler2D returns the four
  // 16-bit slots Y0 / Cb / Y1 / Cr directly.
  if (surface.fourcc == VA_FOURCC_Y210 || surface.fourcc == VA_FOURCC_Y212 ||
      surface.fourcc == VA_FOURCC_Y216)
  {
    out.fourcc = DRM_FORMAT_ABGR16161616;
    out.width = (out.width + 1) >> 1;
  }

  out.fd = object.fd;
  out.offset = layer.offset[0];
  out.pitch = layer.pitch[0];
  out.modifier = object.drm_format_modifier;
  return LayerFault::NONE;
}

/*!
 * \brief The attributes of the EGL image of a layer
 *
 * The modifier of its object goes with them where EGL takes modifiers (MODIFIERS_EXTENSION), linear
 * too. DRM_FORMAT_MOD_INVALID is no layout but the driver's word that it gives none: it is never
 * passed as a modifier, and the buffer is imported with the layout it has of its own. A layout with
 * a modifier other than linear where EGL takes no modifiers is not imported (nothing): EGL would
 * take the buffer without its layout. The bridge decides the same
 * (tools/dvbridge/dvbridge_dmabuf.c, make_planes()).
 */
std::optional<CEGLAttributes<8>> ImportAttributes(const LayerImport& layer, bool modifiers)
{
  if (!modifiers && layer.modifier != DRM_FORMAT_MOD_INVALID &&
      layer.modifier != DRM_FORMAT_MOD_LINEAR)
    return std::nullopt;

  CEGLAttributes<8> attribs; // 6 static + 2 modifiers
  attribs.Add({{EGL_LINUX_DRM_FOURCC_EXT, layer.fourcc},
               {EGL_WIDTH, layer.width},
               {EGL_HEIGHT, layer.height},
               {EGL_DMA_BUF_PLANE0_FD_EXT, layer.fd},
               {EGL_DMA_BUF_PLANE0_OFFSET_EXT, static_cast<EGLint>(layer.offset)},
               {EGL_DMA_BUF_PLANE0_PITCH_EXT, static_cast<EGLint>(layer.pitch)}});
  if (modifiers && layer.modifier != DRM_FORMAT_MOD_INVALID)
    attribs.Add(
        {{EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, static_cast<EGLint>(layer.modifier & 0xffffffffu)},
         {EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, static_cast<EGLint>(layer.modifier >> 32)}});
  return attribs;
}

} // namespace

void CVaapi2Texture::Init(InteropInfo& interop)
{
  m_interop = interop;
  m_hasPlaneModifiers = CEGLUtils::HasExtension(m_interop.eglDisplay, MODIFIERS_EXTENSION);
}

// A descriptor belongs to one export. Keep its objects alive until EGL
// has taken its references, or close them before waiting on a cache hit.
struct CVaapi2Texture::Export
{
  explicit Export(CVaapiRenderPicture* pic)
  {
    for (auto& object : surface.objects)
      object.fd = -1;
    status = vaExportSurfaceHandle(
        pic->vadsp, pic->procPic.videoSurface, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
        VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS, &surface);
  }

  Export(const Export&) = delete;
  Export& operator=(const Export&) = delete;
  ~Export()
  {
    if (status == VA_STATUS_SUCCESS)
      Close();
  }

  void Close()
  {
    for (uint32_t i = 0; i < surface.num_objects && i < std::size(surface.objects); ++i)
    {
      const int fd = surface.objects[i].fd;
      if (fd >= 0)
        close(fd);
    }
    surface.num_objects = 0;
  }

  VADRMPRIMESurfaceDescriptor surface;
  VAStatus status;
};

bool CVaapi2Texture::Import(CVaapiRenderPicture* pic)
{
  if (m_imported)
    return true;

  const Export exported(pic);
  if (exported.status != VA_STATUS_SUCCESS)
  {
    CLog::Log(LOGWARNING, "CVaapi2Texture::Import: vaExportSurfaceHandle failed - Error: {} ({})",
              vaErrorStr(exported.status), exported.status);
    return false;
  }
  return ImportExported(pic, exported);
}

bool CVaapi2Texture::ImportExported(CVaapiRenderPicture* pic, const Export& exported)
{
  auto failImport = [this]()
  {
    // also destroys images/textures a partly failed import created
    Reset();
    return false;
  };

  const auto& surface = exported.surface;
  if (!surface.num_layers || !surface.num_objects || surface.num_objects > std::size(surface.objects))
    return failImport();

  const VAStatus status = vaSyncSurface(pic->vadsp, pic->procPic.videoSurface);
  if (status != VA_STATUS_SUCCESS)
  {
    CLog::Log(LOGERROR, "CVaapi2Texture::Import: vaSyncSurface - Error: {} ({})",
              vaErrorStr(status), status);
    return failImport();
  }

  m_textureSize.Set(pic->DVDPic.iWidth, pic->DVDPic.iHeight);

  for (uint32_t layerNo = 0; layerNo < surface.num_layers; layerNo++)
  {
    // Hades: the layer as the probe of its format took it (DescribeLayer(), ImportAttributes())
    LayerImport layer;
    switch (DescribeLayer(surface, layerNo, m_textureSize.Width(), m_textureSize.Height(), layer))
    {
      case LayerFault::NONE:
        break;
      case LayerFault::PLANES:
        CLog::Log(LOGDEBUG,
                  "CVaapi2Texture::Import: DRM-exported layer has {} planes - only 1 supported",
                  surface.layers[layerNo].num_planes);
        return failImport();
      case LayerFault::OBJECT:
        CLog::Log(LOGERROR,
                  "CVaapi2Texture::Import: layer {} plane {} object_index {} >= num_objects {}",
                  layerNo, 0, surface.layers[layerNo].object_index[0], surface.num_objects);
        return failImport();
      case LayerFault::LAYERS:
        CLog::Log(LOGDEBUG,
                  "CVaapi2Texture::Import: DRM-exported surface {} layers - only 1 or 2 supported",
                  surface.num_layers);
        return failImport();
    }

    const auto attribs = ImportAttributes(layer, m_hasPlaneModifiers);
    if (!attribs)
    {
      CLog::Log(LOGERROR,
                "CVaapi2Texture::Import: the surface has a layout of DRM format modifier {:#x}, "
                "and EGL takes no modifiers ({}): not imported",
                layer.modifier, MODIFIERS_EXTENSION);
      return failImport();
    }

    // (one layer: a packed format, bound to m_y and m_vu left unused; two: luma and chroma)
    MappedTexture* texture = layerNo == 0 ? &m_y : &m_vu;
    texture->eglImage = m_interop.eglCreateImageKHR(m_interop.eglDisplay, EGL_NO_CONTEXT,
                                                    EGL_LINUX_DMA_BUF_EXT, nullptr, attribs->Get());
    if (!texture->eglImage)
    {
      CEGLUtils::Log(LOGERROR, "Failed to import VA DRM surface into EGL image");
      return failImport();
    }

    glGenTextures(1, &texture->glTexture);
    glBindTexture(m_interop.textureTarget, texture->glTexture);
    m_interop.glEGLImageTargetTexture2DOES(m_interop.textureTarget, texture->eglImage);
    glBindTexture(m_interop.textureTarget, 0);
  }

  m_imported = true;
  return true;
}

void CVaapi2Texture::Reset()
{
  for (auto texture : {&m_y, &m_vu})
  {
    if (texture->eglImage != EGL_NO_IMAGE_KHR)
    {
      m_interop.eglDestroyImageKHR(m_interop.eglDisplay, texture->eglImage);
      texture->eglImage = EGL_NO_IMAGE_KHR;
      glDeleteTextures(1, &texture->glTexture);
      texture->glTexture = 0;
    }
  }

  m_imported = false;
}

GLuint CVaapi2Texture::GetTextureY()
{
  return m_y.glTexture;
}

GLuint CVaapi2Texture::GetTextureVU()
{
  return m_vu.glTexture;
}

CSizeInt CVaapi2Texture::GetTextureSize()
{
  return m_textureSize;
}

namespace
{

// separate-layers export: one plane per layer, keyed like the DRMPRIME path.
// width/height are the picture dims because CVaapi2Texture::Import sizes the
// EGL images from those, not from the aligned surface dims.
std::optional<DRMPRIME::DmaBufIdentity> IdentityFromVaDescriptor(
    const VADRMPRIMESurfaceDescriptor& surface, uint32_t width, uint32_t height)
{
  if (surface.num_objects < 1 || surface.num_objects > AV_DRM_MAX_PLANES ||
      surface.num_objects > std::size(surface.objects) ||
      surface.num_layers < 1 || surface.num_layers > 2)
    return std::nullopt;

  DRMPRIME::DmaBufIdentity identity;
  identity.nbObjects = surface.num_objects;
  for (uint32_t i = 0; i < surface.num_objects; i++)
  {
    if (!DRMPRIME::StatInode(surface.objects[i].fd, identity.inode[i]))
      return std::nullopt;
    identity.modifier[i] = surface.objects[i].drm_format_modifier;
  }

  identity.width = width;
  identity.height = height;
  identity.format = surface.fourcc;
  identity.nbLayers = surface.num_layers;
  identity.nbPlanes = surface.num_layers;
  for (uint32_t i = 0; i < surface.num_layers; i++)
  {
    // A hit must meet the same one-plane-per-layer contract as an import.
    if (surface.layers[i].num_planes != 1 || surface.layers[i].object_index[0] >= surface.num_objects)
      return std::nullopt;
    identity.objectIndex[i] = surface.layers[i].object_index[0];
    identity.offset[i] = surface.layers[i].offset[0];
    identity.pitch[i] = surface.layers[i].pitch[0];
  }

  return identity;
}

} // namespace

void CVaapiTexturePool::Init(InteropInfo& interop)
{
  m_interop = interop;
}

CVaapi2Texture* CVaapiTexturePool::Get(CVaapiRenderPicture* pic,
                                       std::span<CVaapiTexture* const> inUse)
{
  CVaapi2Texture::Export exported(pic);
  if (exported.status != VA_STATUS_SUCCESS)
  {
    CLog::Log(LOGWARNING, "CVaapiTexturePool::{}: vaExportSurfaceHandle failed - Error: {} ({})",
              __FUNCTION__, vaErrorStr(exported.status), exported.status);
    return nullptr;
  }

  const auto& surface = exported.surface;
  const auto identity = IdentityFromVaDescriptor(surface, pic->DVDPic.iWidth, pic->DVDPic.iHeight);
  if (!identity)
    return nullptr;

  // The VA fourcc describes the whole surface. EGL imports each layer with
  // its own DRM fourcc, even when the objects and strides are unchanged.
  const uint64_t formats = surface.layers[0].drm_format |
                           (surface.num_layers == 2
                                ? static_cast<uint64_t>(surface.layers[1].drm_format) << 32
                                : 0);
  uint32_t handle = m_cache.Lookup(*identity, formats);
  if (handle)
  {
    exported.Close();
    // A cached texture still needs this frame's decode done.
    const VAStatus status = vaSyncSurface(pic->vadsp, pic->procPic.videoSurface);
    if (status != VA_STATUS_SUCCESS)
    {
      CLog::Log(LOGERROR, "CVaapiTexturePool::{}: vaSyncSurface - Error: {} ({})", __FUNCTION__,
                vaErrorStr(status), status);
      return nullptr;
    }
  }
  else
  {
    size_t slot;
    if (!m_free.empty())
    {
      slot = m_free.back();
      m_free.pop_back();
    }
    else
    {
      slot = m_entries.size();
      m_entries.push_back(std::make_unique<CVaapi2Texture>());
      m_entries[slot]->Init(m_interop);
    }

    // Import exactly the memory and layout used for the lookup.
    if (!m_entries[slot]->ImportExported(pic, exported))
    {
      m_free.push_back(slot);
      return nullptr;
    }
    exported.Close();
    handle = static_cast<uint32_t>(slot) + 1;
    m_cache.Insert(*identity, handle, formats);
  }

  // Only build the pin list when something could actually be released.
  // A hit can still retire a texture after its last pin went away.
  if (!m_cache.NeedsReap())
    return m_entries[handle - 1].get();

  // protect the returned texture and every texture in use. scan m_entries, not the
  // cache: a texture whose cache entry Lookup already doomed is gone from the cache
  // but can still be in use
  std::vector<uint32_t> protect;
  protect.reserve(inUse.size() + 1);
  protect.push_back(handle);
  for (size_t slot = 0; slot < m_entries.size(); slot++)
  {
    if (std::find(inUse.begin(), inUse.end(), m_entries[slot].get()) != inUse.end())
      protect.push_back(static_cast<uint32_t>(slot) + 1);
  }

  for (uint32_t doomed : m_cache.Reap(protect))
  {
    m_entries[doomed - 1]->Reset();
    m_free.push_back(doomed - 1);
  }

  return m_entries[handle - 1].get();
}

void CVaapiTexturePool::ReleaseAll()
{
  m_cache.TakeAll();
  for (auto& entry : m_entries)
  {
    if (entry)
      entry->Reset();
  }
  m_entries.clear();
  m_free.clear();
}

bool CVaapi2Texture::TestEsh(VADisplay vaDpy, EGLDisplay eglDisplay, std::uint32_t rtFormat, std::int32_t pixelFormat)
{
  int width = 1920;
  int height = 1080;

  PFNEGLCREATEIMAGEKHRPROC eglCreateImageKHR = (PFNEGLCREATEIMAGEKHRPROC) eglGetProcAddress("eglCreateImageKHR");
  PFNEGLDESTROYIMAGEKHRPROC eglDestroyImageKHR = (PFNEGLDESTROYIMAGEKHRPROC) eglGetProcAddress("eglDestroyImageKHR");
  if (!eglCreateImageKHR || !eglDestroyImageKHR)
  {
    return false;
  }

  // create surfaces
  VASurfaceID surface;
  VAStatus status;

  VASurfaceAttrib attribs = {};
  attribs.flags = VA_SURFACE_ATTRIB_SETTABLE;
  attribs.type = VASurfaceAttribPixelFormat;
  attribs.value.type = VAGenericValueTypeInteger;
  attribs.value.value.i = pixelFormat;

  if (vaCreateSurfaces(vaDpy, rtFormat,
        width, height,
        &surface, 1, &attribs, 1) != VA_STATUS_SUCCESS)
  {
    return false;
  }

  // check interop
  VADRMPRIMESurfaceDescriptor drmPrimeSurface;
  status = vaExportSurfaceHandle(vaDpy, surface,
    VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
    VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS,
    &drmPrimeSurface);

  bool result = false;

  if (status == VA_STATUS_SUCCESS)
  {
    // Hades: every layer of the surface, as Import() takes it (DescribeLayer(), ImportAttributes()):
    // the probe imported the first layer alone, with attributes of its own
    const bool modifiers = CEGLUtils::HasExtension(eglDisplay, MODIFIERS_EXTENSION);
    result = drmPrimeSurface.num_layers > 0;
    for (uint32_t layerNo = 0; result && layerNo < drmPrimeSurface.num_layers; layerNo++)
    {
      LayerImport layer;
      const LayerFault fault = DescribeLayer(drmPrimeSurface, layerNo, width, height, layer);
      if (fault == LayerFault::OBJECT)
        CLog::Log(LOGERROR, "CVaapi2Texture::TestEsh: object_index {} >= num_objects {}",
                  drmPrimeSurface.layers[layerNo].object_index[0], drmPrimeSurface.num_objects);
      const auto attribs =
          fault == LayerFault::NONE ? ImportAttributes(layer, modifiers) : std::nullopt;
      if (fault == LayerFault::NONE && !attribs)
        CLog::Log(LOGWARNING,
                  "CVaapi2Texture::TestEsh: the surface of VA fourcc {:#010x} has a layout of DRM "
                  "format modifier {:#x}, and EGL takes no modifiers ({}): not offered",
                  static_cast<uint32_t>(pixelFormat), layer.modifier, MODIFIERS_EXTENSION);
      EGLImageKHR eglImage = attribs
                                 ? eglCreateImageKHR(eglDisplay, EGL_NO_CONTEXT,
                                                     EGL_LINUX_DMA_BUF_EXT, nullptr, attribs->Get())
                                 : EGL_NO_IMAGE_KHR;
      if (eglImage)
        eglDestroyImageKHR(eglDisplay, eglImage);
      else
        result = false;
    }

    for (uint32_t object = 0;
         object < drmPrimeSurface.num_objects && object < std::size(drmPrimeSurface.objects);
         object++)
    {
      close(drmPrimeSurface.objects[object].fd);
    }
  }

  vaDestroySurfaces(vaDpy, &surface, 1);

  return result;
}

void CVaapi2Texture::TestInteropFormats(VADisplay vaDpy, EGLDisplay eglDisplay, CCapabilities& caps)
{
  // NV12 is the importability gate. If EGL cannot import the baseline 8-bit
  // 4:2:0 surface, no other VAAPI fourcc will import either; skip the rest.
  if (!TestEsh(vaDpy, eglDisplay, VA_RT_FORMAT_YUV420, VA_FOURCC_NV12))
    return;

  // Iterate the central format table; any fourcc whose TestEsh round-trip
  // succeeds is added to caps. Future fourccs are added by extending the
  // table - no probe-side changes needed.
  for (const auto& fmt : kVaFormatTable)
  {
    if (TestEsh(vaDpy, eglDisplay, fmt.vaRtFormat, fmt.vaFourcc))
      caps.Add(fmt.pixFmt);
  }
}
