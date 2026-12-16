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
 * \brief Hades: HDMI VRR left off in a mode set (NV_HDMI_VRR_OFF of nvidia-drm,
 *        nvidia-open-kernel-modules-9051 and 9074)
 *
 * NVKMS turns HDMI VRR on in every mode set of a display that declares it, from 50 Hz and 720 lines
 * up and from 110 % of the display's VRR minimum, and then sends the EMP of HDMI VRR with every
 * frame, whether flips use VRR or not. Kodi flips with VRR (VRR_ENABLED) only for a video at its own
 * rate (VrrVideo.h, off by default); otherwise the
 * refresh of the mode stays fixed, and the EMP only tells the display that VRR is on. nvidia-drm
 * gives NV_HDMI_VRR_OFF to every connector with a TMDS output of the GPU (an HDMI connector, the
 * TMDS output of a dual-mode DisplayPort one: nvidia-open-kernel-modules-9074; 9051 gave it only
 * where HDR10+ needs it, Turing and Ampere): with 1, the mode set asks NVKMS for no Adaptive-Sync, so
 * no EMP goes out. A change of it needs a mode set.
 *
 * Kodi asks for it (Reason()):
 *  - in every mode set it makes while "HDMI variable refresh rate (VRR)" (System > Display,
 *    videoscreen.hadeshdmivrr) is off, the default: Kodi has no use for VRR in the menus or for a
 *    video at the fixed refresh of its mode, and some TVs go to their game mode while it is on.
 *    On leaves it to the driver, as LibreELEC does, and so does "Video at its own rate with VRR"
 *    (videoscreen.hadesvrrvideomode, off by default) where it takes the display: every mode set
 *    with "Always", those of a display without modes at the rate of films with "Where the display
 *    has no mode at the video's rate" (Allowed(), VRR_VIDEO::VrrInModeSets());
 *  - in the mode set of an HDR10+ video (Wanted()): on Turing and Ampere the SOR of a head has one
 *    slot for an InfoFrame of a client next to the HDR one, the generic InfoFrame slot, where HDR10+
 *    goes (nvidia-open-kernel-modules-9020), and the EMP of HDMI VRR takes it. Ada sends HDR10+ in a
 *    shared generic slot and Blackwell has slots of its own: there it changes nothing for HDR10+, and
 *    nothing that Kodi uses. Only the mode set that the video makes anyway: the commit that the hold
 *    of the change of mode of the video releases (CHDR10PlusOutput::WithMode()). Never a change of
 *    mode for it.
 * Any other mode set puts it back to 0 (Stage()), the GUI's after the video among them: until then
 * it stays as it was, which changes nothing that Kodi uses. A test of the request that fails with it
 * is made again without it and without the HDR10+ payload (Without()): the video then goes out as it
 * would without this, as HDR10, and the log says so.
 *
 * Native Dolby Vision leaves it off too, with the rest of the state of its transport
 * (COutputHandover: the property is captured, set to 1 with the transport and put back with its
 * end): the EMP of HDMI VRR would go out beside the Dolby InfoFrame in every mode of 50 Hz and up
 * on a display that declares HDMI VRR. While native Dolby Vision has the output, nothing here
 * stages it (Stage(): nativeDV); its end puts back what the settings ask for then (AtHandBack()).
 *
 * A change of the settings while the menus show goes out at once, in a mode set of its own
 * (ModesetForSetting()), as a change of the resolution does: the menus then have the mode that the
 * next video counts on.
 */
class CHdmiVrrOff
{
public:
  static constexpr const char* PROPERTY = "NV_HDMI_VRR_OFF";

  //! Why the mode set of a commit asks for HDMI VRR off (Reason())
  enum class Why
  {
    NONE, //!< it does not: the driver decides, as before
    SETTING, //!< "HDMI variable refresh rate (VRR)" is off (videoscreen.hadeshdmivrr)
    HDR10PLUS, //!< the video sends HDR10+ in the commit of its mode (Wanted())
  };

  /*!
   * \brief Whether the mode sets that Kodi makes leave HDMI VRR to the driver: "HDMI variable
   *        refresh rate (VRR)" is on (off by default), or the display is one where a video goes at
   *        its own rate with VRR (vrrVideoHere, VRR_VIDEO::VrrInModeSets(): "Video at its own rate
   *        with VRR" is "Always", or it is "Where the display has no mode at the video's rate" and
   *        the display declares VRR and has no mode of the rate of films at any resolution): there
   *        the menus keep VRR, as the driver gives it (and as LibreELEC and Hades 1.0 left it). With
   *        it off, the default, every mode set keeps HDMI VRR off.
   */
  static constexpr bool Allowed(bool hdmiVrrSetting, bool vrrVideoHere)
  {
    return hdmiVrrSetting || vrrVideoHere;
  }

  /*!
   * \brief Why the mode set of a commit asks for HDMI VRR off: the setting first (off, it holds for
   *        every mode set that Kodi makes), then HDR10+ (Wanted() of that commit). With the settings
   *        allowing it, the answer is the one Kodi gave before the setting: HDR10+ or nothing.
   * \param settingAllowsVrr Allowed() of the two settings (false, their default, where they
   *        cannot be read)
   * \param hdr10PlusWanted Wanted() for this commit
   */
  static constexpr Why Reason(bool settingAllowsVrr, bool hdr10PlusWanted)
  {
    return !settingAllowsVrr ? Why::SETTING : hdr10PlusWanted ? Why::HDR10PLUS : Why::NONE;
  }

  /*!
   * \brief Whether the mode set of a video asks for HDMI VRR off: the connector has the property;
   *        the request is the commit of the mode of the video (withMode); the video sends HDR10+
   *        (hdr10Plus: a payload that goes out to the display, or Dolby Vision sent as HDR10+ that
   *        will have one); the display declares HDMI VRR; and the mode is one NVKMS would turn HDMI
   *        VRR on in (nvGetAllowedDpyVrrType(): vVisible 720 or more, RRx1k 50000 or more).
   *        Not where the driver sends HDR10+ in a slot that the EMP of HDMI VRR does not take
   *        (withVrrSlot: NV_HDR10PLUS_WITH_VRR, nvidia-open-kernel-modules-9082: Ada, Blackwell),
   *        where VRR off would gain nothing for HDR10+ and take VRR from the video.
   */
  static bool Wanted(bool property,
                     bool withMode,
                     bool hdr10Plus,
                     bool displayVrr,
                     int vdisplay,
                     int64_t refreshMilliHz,
                     bool withVrrSlot = false)
  {
    return property && withMode && hdr10Plus && displayVrr && !withVrrSlot && vdisplay >= 720 &&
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
   * \brief Whether a change of the settings (Allowed()) goes out at once, in a mode set of its own
   *        (StageHdmiVrrOff()): the settings changed since the menus last saw them, no mode set is
   *        on its way, native Dolby Vision does not have the output and no video plays (the mode
   *        set at the end of a video, or of the next one, takes it). Before (1.1g), a change waited
   *        for the next mode set, and the menus kept the mode they had: with "Always" turned on,
   *        their mode had HDMI VRR off, the next video changed the mode instead of going with VRR
   *        (VRR_VIDEO::RefusedForModeSetOnly()), and native Dolby Vision gave back the value it
   *        found, so that its end made two changes of mode in a row (the LG C5, 2026-11-19 10:04:06
   *        and 10:04:07, after which the TV stayed black).
   */
  static constexpr bool ModesetForSetting(bool settingsChanged,
                                          bool modesetPending,
                                          bool nativeDV,
                                          bool videoPlaying)
  {
    return settingsChanged && !modesetPending && !nativeDV && !videoPlaying;
  }

  /*!
   * \brief The value that the end of native Dolby Vision puts back (COutputHandover: what it found
   *        when it started, unless Kodi says otherwise, CWinSystemGbm::HandBackIntents()): what
   *        the settings ask of Kodi's mode sets now (Reason() without HDR10+, which only the mode
   *        set of an HDR10+ video asks for), so that the mode set that ends it is the one that the
   *        menus need, and no other follows it
   */
  static constexpr uint64_t AtHandBack(bool settingAllowsVrr)
  {
    return Reason(settingAllowsVrr, false) != Why::NONE ? 1 : 0;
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
