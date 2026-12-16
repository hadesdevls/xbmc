/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "drm/DRMStereo.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

#include <drm_fourcc.h>

/*!
 * \brief Hades: the frame of an HDMI 3D frame-packed mode of nvidia-drm in buffers that Kodi
 *        allocates itself, where the driver refuses the window's (issue #33)
 *
 * nvidia-drm gives NVKMS, whose hardware does the frame packing, the lines of each eye of the one
 * buffer as a surface of its own (DRMStereo.h, NVKMS_SURFACE_OFFSET_ALIGNMENT). It registers a
 * framebuffer with NVKMS only where its memory is video memory (nvidia-drm-fb.c,
 * nv_drm_framebuffer_init(): no NVKMS surface where !isVidmem on a GPU that has video memory), and
 * refuses a commit of a framebuffer without one, in a 2D mode as in a frame-packed one
 * (nvidia-drm-crtc.c, plane_req_config_update(); nvidia-drm-fb.c,
 * nv_drm_framebuffer_get_frame_packed_surfaces()). The window's buffers of a frame-packed mode are
 * made by the EGL of NVIDIA's driver (egl-gbm: the images of an EGLStream, with the one modifier
 * DRM_FORMAT_MOD_LINEAR, which the driver asks for that mode), and where that driver places them is
 * not in any source that can be read. The buffers that Kodi allocates itself are made by GBM for
 * scanout (GBM_BO_USE_SCANOUT), as Kodi's own buffers of more than 8 bits are, which nvidia-drm has
 * scanned out on the 580 driver (issue #17).
 *
 * So the window's buffer is asked first, in a test commit of the frame-packed mode: where the driver
 * takes it, nothing changes. Only where it refuses it are Kodi's own buffers made (8 bits, the
 * format of the window, DRM_FORMAT_MOD_LINEAR, the size of the window's buffer) and asked the same;
 * where the driver takes them, the frames go out through them, drawn upright into a framebuffer
 * object and flipped by the GPU into the buffer that goes to the screen (the plane of a frame-packed
 * mode takes no rotation, so it cannot reflect them). What the two answers say of the refusal is
 * told in kodi.log (Decide()).
 */
namespace KODI::WINDOWING::GBM::FP_OWN
{

//! What a test commit of the frame-packed mode said of a buffer
enum class Asked
{
  TAKEN,
  REFUSED,
  NOT_ASKED //!< no test could be made (no atomic output, the output is off, no plane or mode)
};

//! \brief The answer of CDRMUtils::TestFramePacked() (nothing: not asked)
inline Asked AskedOf(std::optional<bool> taken)
{
  if (!taken)
    return Asked::NOT_ASKED;
  return *taken ? Asked::TAKEN : Asked::REFUSED;
}

/*!
 * \brief Whether Kodi makes buffers of its own for a frame-packed mode
 * \param framePackedByOffsets the mode is frame packed and the driver is nvidia-drm
 *        (CDRMUtils::FramePackedByOffsets()): never in any other mode or with any other driver
 * \param gles Kodi draws with OpenGL ES (COwnScanout draws through framebuffer objects of GLES)
 * \param window what the test said of the window's buffer: only where the driver refused it
 */
inline bool MakeOwn(bool framePackedByOffsets, bool gles, Asked window)
{
  return framePackedByOffsets && gles && window == Asked::REFUSED;
}

/*!
 * \brief Whether the driver's dumb buffers are made after GBM's (COwnScanout::Memory::DUMB): where
 *        GBM's own buffers could not be made (NVIDIA's GBM refuses a linear buffer for scanout and
 *        rendering: "Invalid argument"), or the driver did not take every one of them. nvidia-drm
 *        makes a dumb buffer in video memory, pitch linear, for scanout (nvidia-drm-gem-nvkms-
 *        memory.c, nv_drm_dumb_create()), which is what a frame-packed mode needs of it.
 * \param ownMade GBM's own buffers were made and passed their checks
 * \param ownTaken what the test commits said of them
 */
inline bool TryDumb(bool ownMade, Asked ownTaken)
{
  return !ownMade || ownTaken != Asked::TAKEN;
}

/*!
 * \brief (1.2.3) Whether the block-linear buffers that the GPU draws into are used
 *        (COwnScanout::Memory::GBM_EYES), which come first: NVIDIA's EGL draws into no linear
 *        buffer (its GBM makes none for scanout and rendering, and a dumb buffer imported into it
 *        is no target of GL, "storage error 0x502": RTX 4080 SUPER, 620.73.04), so where the
 *        driver takes those, nothing is read back; otherwise the linear ones as before
 * \param made they were made and passed their checks (COwnScanout::EyesProbe())
 * \param taken what the test commits said of them: taken only where every one of them was taken
 */
inline bool EyesTaken(bool made, Asked taken)
{
  return made && taken == Asked::TAKEN;
}

//! Which buffers the frame-packed frame goes to the driver in
enum class Use
{
  WINDOW,
  OWN
};

//! What the answers say of the refusal of the window's buffer
enum class Cause
{
  NONE, //!< the window's buffer was taken, or not asked: nothing was refused
  BUFFER, //!< Kodi's own buffer was taken: the driver refused the window's buffer for itself
  NOT_BUFFER, //!< Kodi's own buffer was refused too: what the driver refuses is not the buffer
  NOT_KNOWN //!< Kodi's own buffers could not be made, or not asked
};

struct Verdict
{
  Use use{Use::WINDOW};
  Cause cause{Cause::NONE};
};

/*!
 * \param window what the test said of the window's buffer
 * \param ownMade Kodi's own buffers were made and passed their checks (GL, the demands of the
 *        driver: CDRMUtils::FramePackedBufferUsable())
 * \param ownTaken what the test said of them: taken only where every one of them was taken
 */
inline Verdict Decide(Asked window, bool ownMade, Asked ownTaken)
{
  if (window != Asked::REFUSED)
    return {Use::WINDOW, Cause::NONE};
  if (!ownMade || ownTaken == Asked::NOT_ASKED)
    return {Use::WINDOW, Cause::NOT_KNOWN};
  if (ownTaken == Asked::TAKEN)
    return {Use::OWN, Cause::BUFFER};
  return {Use::WINDOW, Cause::NOT_BUFFER};
}

/*!
 * \brief The lines of a frame-packed frame, from the first one of the buffer (its top line): the
 *        left eye, the gap of the active space, the right eye; each [first, end)
 */
struct Rows
{
  int leftFirst{0};
  int leftEnd{0};
  int gapFirst{0};
  int gapEnd{0};
  int rightFirst{0};
  int rightEnd{0};
};

//! \brief The rows of a frame-packed mode (the right eye from line vtotal, as nvidia-drm takes it:
//! nvidia-drm-crtc.c, plane_config_update_frame_packed()); nothing for any other mode
inline std::optional<Rows> RowsOf(const STEREO::Mode& mode)
{
  if (STEREO::LayoutOf(mode.flags) != STEREO::Layout::FRAME_PACKING || mode.vdisplay == 0 ||
      mode.vtotal <= mode.vdisplay)
    return std::nullopt;
  const int eye = mode.vdisplay;
  const int total = mode.vtotal;
  return Rows{0, eye, eye, total, total, total + eye};
}

/*!
 * \brief Whether one of Kodi's own buffers holds the frame of the mode: as tall as the frame (the
 *        right eye's last line included: STEREO::ScanoutHeight()) and as wide as the mode
 * \param width, height of the buffer
 */
inline bool HoldsFrame(const STEREO::Mode& mode, int width, int height)
{
  const auto rows = RowsOf(mode);
  return rows && width >= mode.hdisplay && height >= rows->rightEnd;
}

//! For kodi.log
inline const char* CauseText(Cause cause)
{
  switch (cause)
  {
    case Cause::BUFFER:
      return "the driver refused the window's buffer itself, and takes one in video memory";
    case Cause::NOT_BUFFER:
      return "the driver refuses Kodi's own buffers in video memory as well: it refuses something "
             "else of the mode than the buffer's memory (the kernel log says what, for each test, "
             "in its lines \"Hades: HDMI 3D frame packing refused\")";
    case Cause::NOT_KNOWN:
      return "Kodi's own buffers could not be made or asked: what the driver refuses is not known "
             "here (the kernel log says why, in its lines \"Hades: HDMI 3D frame packing "
             "refused\")";
    case Cause::NONE:
    default:
      return "nothing was refused";
  }
}

//! (Hades, 1.3) The buffers of a frame-packed mode that the GPU puts each eye into (COwnScanout,
//! Memory::GBM_EYES) can be of this depth: 4 bytes a pixel, so that their lines, their pitch and the
//! block row of the right eye are those of the buffers of 8 bits, and values that EyesProbe() reads
//! back as they were written
constexpr bool EyesBits(int bits)
{
  return bits == 8 || bits == 10;
}

/*!
 * \brief (Hades, 1.3, issue #33) The formats of 10 bits that the plane of the output takes, in the
 *        order of its list, for Kodi's own buffers of a frame-packed mode where the video has more
 *        than 8 bits (CWinSystemGbmEGLContext::FramePackedDeepStart())
 *
 * A video of HDR10 went out at 8 bits in a frame-packed mode: its window, and Kodi's own buffers in
 * its place, had 8 bits. These are 4 bytes a pixel, as those of 8 bits (EyesBits()). Half floats (8
 * bytes a pixel) are not among them: 10 bits are the depth of HDR10 itself, and Kodi's own buffers of
 * a video of more than 8 bits in a 2D mode take them first too (OwnScanoutStart()).
 * \param active the formats that the plane takes (outputformat::drm of the active ones)
 */
inline std::vector<uint32_t> DeepEyesFormats(const std::vector<uint32_t>& active)
{
  std::vector<uint32_t> deep;
  for (const uint32_t format : active)
    if ((format == DRM_FORMAT_ABGR2101010 || format == DRM_FORMAT_XBGR2101010 ||
         format == DRM_FORMAT_ARGB2101010 || format == DRM_FORMAT_XRGB2101010) &&
        std::find(deep.begin(), deep.end(), format) == deep.end())
      deep.push_back(format);
  return deep;
}

//! (Hades, 1.3) A video of \p videoBits in a frame-packed mode is offered Kodi's own buffers of 10
//! bits (DeepEyesFormats()): with OpenGL ES, where the driver makes the eyes of the one buffer
//! (CDRMUtils::FramePackedByOffsets()), for a video of more than 8 bits, and where the driver did not
//! refuse a commit of that mode with them on this display before (\p refusedBefore)
constexpr bool TryDeep(bool framePackedByOffsets, bool gles, int videoBits, bool refusedBefore)
{
  return framePackedByOffsets && gles && videoBits > 8 && !refusedBefore;
}

} // namespace KODI::WINDOWING::GBM::FP_OWN
