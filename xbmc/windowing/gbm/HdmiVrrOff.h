/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <optional>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Hades: HDMI VRR left off in the mode set of an HDR10+ video on Turing and Ampere
 *        (NV_HDMI_VRR_OFF of nvidia-drm, nvidia-open-kernel-modules-9051)
 *
 * On Turing and Ampere the SOR of a head has one slot for an InfoFrame of a client next to the
 * HDR one: the generic InfoFrame slot, where HDR10+ goes (nvidia-open-kernel-modules-9020). NVKMS
 * turns HDMI VRR on in every mode set of a display that declares it, from 50 Hz and 720 lines up,
 * and then sends the EMP of HDMI VRR in that slot with every frame, whether flips use VRR or not:
 * HDR10+ is refused there (Ada sends it in a shared generic slot then; Blackwell has slots of its
 * own). Kodi never flips with VRR. nvidia-drm gives these connectors NV_HDMI_VRR_OFF (only where
 * it frees the slot for HDR10+: Turing and Ampere, not GA10x where RM keeps the slot for its ACR
 * workaround): with 1, the mode set asks NVKMS for no Adaptive-Sync, so no EMP goes out and HDR10+
 * has the slot. A change of it needs a mode set.
 *
 * Kodi sets it only in the mode set that the video makes anyway: the commit that the hold of the
 * change of mode of the video releases (CHDR10PlusOutput::WithMode()), and only where it is what
 * stands between the video and HDR10+ (Wanted()): never a change of mode for it. Any other mode set
 * puts it back to 0 (Stage()), the GUI's after the video among them: until then it stays as it was,
 * which changes nothing that Kodi uses (the display does not get the EMP of VRR). A test of the
 * request that fails with it is made again without it and without the HDR10+ payload (Without()):
 * the video then goes out as it would without this, as HDR10, and the log says so.
 *
 * Native Dolby Vision leaves it off too, with the rest of the state of its transport
 * (COutputHandover: the property is captured, set to 1 with the transport and put back with its
 * end): the EMP of HDMI VRR would go out beside the Dolby InfoFrame in every mode of 50 Hz and up
 * on
 * a display that declares HDMI VRR, and Kodi never flips with VRR. While native Dolby Vision has
 * the
 * output, nothing here stages it (Stage(): nativeDV).
 */
class CHdmiVrrOff
{
public:
  static constexpr const char* PROPERTY = "NV_HDMI_VRR_OFF";

  /*!
   * \brief Whether the mode set of a video asks for HDMI VRR off: the connector has the property;
   *        the request is the commit of the mode of the video (withMode); the video sends HDR10+
   *        (hdr10Plus: a payload that goes out to the display, or Dolby Vision sent as HDR10+ that
   *        will have one); the display declares HDMI VRR; and the mode is one NVKMS would turn HDMI
   *        VRR on in (nvGetAllowedDpyVrrType(): vVisible 720 or more, RRx1k 50000 or more)
   */
  static bool Wanted(bool property,
                     bool withMode,
                     bool hdr10Plus,
                     bool displayVrr,
                     int vdisplay,
                     int64_t refreshMilliHz)
  {
    return property && withMode && hdr10Plus && displayVrr && vdisplay >= 720 &&
           refreshMilliHz >= 50000;
  }

  /*!
   * \brief The refresh of a mode as NVKMS's RRx1k has it, which nvidia-drm gives KAPI as
   *        drm_mode_vrefresh() times 1000 (nv_drm_mode_to_nvkms_display_mode()): the refresh in Hz,
   *        rounded to the nearest, in mHz (59.94 Hz is 60000, 49.95 Hz 50000); 0 for a mode that
   *        gives none
   */
  static int64_t RefreshMilliHz(uint32_t clockKHz, uint32_t htotal, uint32_t vtotal)
  {
    if (!clockKHz || !htotal || !vtotal)
      return 0;
    const uint64_t frame = static_cast<uint64_t>(htotal) * vtotal;
    return static_cast<int64_t>((static_cast<uint64_t>(clockKHz) * 1000 + frame / 2) / frame) * 1000;
  }

  /*!
   * \brief The value to put in a request for the property (nothing: leave it as the kernel has it):
   *        only in a request with a mode set (a change of it needs one), and only where it differs
   *        from the kernel's (kernel: nothing without the property)
   */
  static std::optional<uint64_t> Stage(bool modesetPending,
                                       bool wanted,
                                       std::optional<uint64_t> kernel,
                                       bool nativeDV = false)
  {
    // (native Dolby Vision owns the property for as long as it has the output)
    if (nativeDV || !modesetPending || !kernel)
      return std::nullopt;
    const uint64_t want = wanted ? 1 : 0;
    if (*kernel == want)
      return std::nullopt;
    return want;
  }

  /*!
   * \brief A test of a request failed whose value is inRequest: the value to test it again with,
   *        0 (the request asked for VRR off only where the kernel had 0: Stage()), or nothing
   *        where it does not ask for VRR off
   */
  static std::optional<uint64_t> Without(std::optional<uint64_t> inRequest)
  {
    if (!inRequest || *inRequest == 0)
      return std::nullopt;
    return 0;
  }
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
