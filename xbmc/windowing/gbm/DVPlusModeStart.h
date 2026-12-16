/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/EdidHdmiVic.h"

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief Hades: Dolby Vision sent as HDR10+ (CWinSystemGbmGLESContext::DVConversionHDR10Plus()),
 *        the first picture of a video, in the commit of its mode
 *
 * i915 and xe signal 2160p24, 25 and 30 (and 4096x2160p24, and their 1000/1001 rates) with the HDMI
 * VIC in the HDMI vendor InfoFrame and VIC 0 in the AVI InfoFrame; HDR10+ takes that vendor DIP, so
 * with HDR10+ the mode goes out with its CTA VIC in the AVI InfoFrame instead (linux-9954). Only a
 * commit that may change the mode can change the AVI InfoFrame there, so HDR10+ has to be in the
 * commit of the mode of the video (CHDR10PlusOutput::WithMode()); after it, every commit with HDR10+
 * is refused, and after CHDR10PlusOutput::REFUSED_AFTER of them the video goes on as HDR10. A film's
 * own HDR10+ is in that commit with its first frame. Dolby Vision sent as HDR10+ has nothing there
 * as it was: the metadata of a picture are measured on the GPU once it is drawn, and read back a
 * frame or more later. 1.0 RC4 thus sent every Dolby Vision video as HDR10 on i915 at 2160p23.976
 * (issue #2: an i3-1005G1 with a Samsung S90H).
 *
 * Where the driver needs it (NeededFor()), the first picture of the video, drawn for the commit of
 * the mode, waits for its own measurement (WaitNs(): two periods of the mode, 100 ms at most; a
 * change of mode takes far longer at the display); it goes out with it. Where the measurement does
 * not come by then, it goes out with provisional metadata from the level 1 block of its RPU
 * (dvbridge_dvplus_provisional()), until the first measurement replaces them; without a level 1
 * block, as before. The log says which of these it was (For(), After()).
 *
 * nvidia-drm (NeededForNvidia()) takes HDR10+ with a flip, but where its driver names the mode by
 * an HDMI VIC and puts the CTA VIC in the AVI InfoFrame with HDR10+ (nvidia-open-kernel-modules-9050,
 * nvidia-legacy-open-9062: GTX 16 to RTX 40 and driver 580, which say so with the connector property
 * NV_HDR10PLUS_AVI_CTA_VIC; never RTX 50, whose HDR10+ has a slot of its own), the AVI InfoFrame
 * would change a few frames after the mode, at the first HDR10+ frame: there the first picture waits
 * as on i915, so that the AVI InfoFrame goes out with the mode and never changes after it. Everywhere
 * else (amdgpu, nvidia-drm on RTX 50 or at modes and displays without that change, i915 at the other
 * modes: HDR10+ starts with a flip there) nothing changes.
 */
class CDVPlusModeStart
{
public:
  static constexpr int64_t WAIT_MAX_NS = 100000000;

  //! The driver signals this mode otherwise where HDR10+ goes with it: i915 and xe, at the modes
  //! that DRM names by an HDMI VIC (3840x2160 up to 30 Hz, 4096x2160 at 24 Hz)
  static bool NeededFor(std::string_view driver, int width, int height, double refreshHz)
  {
    return (driver == "i915" || driver == "xe") && height == 2160 &&
           (width == 3840 || width == 4096) && refreshHz > 0 && refreshHz < 30.5;
  }

  //! nvidia-drm: the connector says the driver puts the CTA VIC in the AVI InfoFrame with HDR10+
  //! (aviCtaVicProperty: NV_HDR10PLUS_AVI_CTA_VIC), and this mode and display are where it does
  //! (KODI::UTILS::NvkmsAviCtaVicWithHdr10Plus(): the rule of NVKMS, from the raw EDID)
  static bool NeededForNvidia(bool aviCtaVicProperty,
                              const KODI::UTILS::HdmiVicSink& sink,
                              int width,
                              int height,
                              int rrx1k)
  {
    return aviCtaVicProperty &&
           KODI::UTILS::NvkmsAviCtaVicWithHdr10Plus(sink, width, height, rrx1k);
  }

  //! the property of nvidia-drm (nvidia-open-kernel-modules-9052, nvidia-legacy-open-9063)
  static constexpr const char* NVIDIA_PROPERTY = "NV_HDR10PLUS_AVI_CTA_VIC";

  //! How long the first picture waits for its own measurement, for a mode of periodNs a refresh
  static int64_t WaitNs(int64_t periodNs)
  {
    return periodNs > 0 ? std::min<int64_t>(2 * periodNs, WAIT_MAX_NS) : WAIT_MAX_NS;
  }

  enum class Then
  {
    AS_BEFORE, //!< nothing of this: the first picture of a scene waits as it does (DVPlusMeasure())
    WAIT, //!< this picture waits for its measurement, else goes out with provisional metadata
  };

  /*!
   * \brief What a picture just drawn does. needed: NeededFor() the mode on the screen when the
   *        commit is made; withMode: this frame's request is the commit of the mode of the video
   *        (CHDR10PlusOutput::WithMode()); sent: HDR10+ went out already in this video (then the
   *        mode went with it, or did not and this cannot change it)
   */
  static Then For(bool needed, bool withMode, bool sent)
  {
    return needed && withMode && !sent ? Then::WAIT : Then::AS_BEFORE;
  }

  enum class Outcome
  {
    MEASURED, //!< the picture's own measurement came in time
    PROVISIONAL, //!< it did not: provisional metadata from the level 1 block
    NONE, //!< neither: the commit of the mode goes without HDR10+ (as in 1.0 RC4)
  };

  static Outcome After(bool measured, bool provisional)
  {
    return measured ? Outcome::MEASURED : provisional ? Outcome::PROVISIONAL : Outcome::NONE;
  }

  /*!
   * \brief A picture after the commit of the mode that its measurement does not describe yet
   *        (nothing of the video measured): it goes out with the provisional metadata of the
   *        commit of the mode while those were sent, the module sends nothing, and fewer than
   *        lost pictures have gone so: the commits after the mode then keep HDR10+, and i915 the
   *        CTA VIC, without an InfoFrame that comes and goes before the first measurement
   */
  static bool KeepProvisional(bool provisional, bool moduleSends, unsigned int since,
                              unsigned int lost)
  {
    return provisional && !moduleSends && since < lost;
  }

  //! Hades: how HDR10+ starts in the middle of a video whose mode went out without it (the user
  //! chose "Dolby Vision as HDR10+" for the video then: DVBRIDGE::RebuiltHdr10PlusOf())
  enum class MidVideo
  {
    //! with a flip, nothing else changes: amdgpu, i915 and xe at the other modes, nvidia-drm where
    //! NVKMS does not name the mode by an HDMI VIC
    FLIP,
    //! i915 and xe at a mode they name by an HDMI VIC (NeededFor()): they take HDR10+ there only in
    //! a commit that may change the mode (the AVI InfoFrame then names it by its CTA VIC, and no
    //! commit without ALLOW_MODESET can change that), so the next commit sets the mode again, with
    //! the HDR signalling of the video and the first HDR10+ picture, as the start of a video does
    //! (For() then says WAIT for it); without that, every commit with HDR10+ is refused and the
    //! video goes on as HDR10
    MODE_AGAIN,
    //! nvidia-drm where NVKMS names the mode by an HDMI VIC (NeededForNvidia()): the flip that
    //! starts HDR10+ writes the AVI InfoFrame too, with the CTA VIC of the same format
    //! (nvidia-open-kernel-modules-9050); a commit that allows a mode set changes nothing more
    //! there (the mode is the same, so DRM sets no mode)
    AVI_CHANGES,
    //! either of those two, where the AVI InfoFrame names the mode by its CTA VIC already, since
    //! HDR10+ went out at that mode and no mode was set since (CCtaVicKept): i915, xe and NVKMS
    //! keep it until the next change of mode, so HDR10+ starts again with a flip, and nothing else
    //! changes
    CTA_VIC_KEPT,
  };

  //! \param needed NeededFor() the mode on the screen; \param nvidiaAvi NeededForNvidia() for it;
  //! \param kept CCtaVicKept::Kept() for it
  static MidVideo ForMidVideo(bool needed, bool nvidiaAvi, bool kept)
  {
    if ((needed || nvidiaAvi) && kept)
      return MidVideo::CTA_VIC_KEPT;
    return needed ? MidVideo::MODE_AGAIN : nvidiaAvi ? MidVideo::AVI_CHANGES : MidVideo::FLIP;
  }
};

/*!
 * \brief Hades: whether the AVI InfoFrame names the mode on the screen by its CTA VIC since the
 * last
 *        mode set, because HDR10+ went out at it (CDVPlusModeStart::MidVideo::CTA_VIC_KEPT)
 *
 * i915 and xe (linux-9954) and NVKMS (nvidia-open-kernel-modules-9050) put the CTA VIC of a mode
 * that DRM or NVKMS name by an HDMI VIC in the AVI InfoFrame where HDR10+ goes out, and keep it in
 * every commit of the same mode after it, with HDR10+ or without, until the next change of mode.
 * Taken as kept only after a commit that the kernel took with HDR10+ of Kodi's on the connector,
 * and only for that CRTC and mode and while no display was plugged or unplugged since; anything
 * else forgets it, fail-closed (then HDR10+ in the middle of a video sets the mode again, as at the
 * start of a video): any commit that may have set a mode without HDR10+ in it, another mode or
 * CRTC, a hot-plug, a lost device or a hidden output (Lost()).
 */
class CCtaVicKept
{
public:
  //! the mode on the screen, as this looks at it (crtc 0: none known, never kept)
  struct Mode
  {
    uint32_t crtc = 0;
    int width = 0;
    int height = 0;
    int clock = 0;
    int htotal = 0;
    int vtotal = 0;
    uint32_t flags = 0;
    unsigned int hotplugs = 0; //!< the count of hot-plugs of the display watch then
    bool operator==(const Mode&) const = default;
  };

  /*!
   * \brief A commit was made (CWinSystemGbm::FlipPage())
   * \param modeset it may have set a mode (fail-closed: true where that is not known)
   * \param hdr10Plus HDR10+ of Kodi's is on the connector after it, as the kernel keeps
   *        HDR10PLUS_VSIF (CHDR10PlusOutput::Sent())
   * \param mode the mode on the screen after it
   */
  void Committed(bool modeset, bool hdr10Plus, const Mode& mode)
  {
    if (hdr10Plus && mode.crtc != 0)
    {
      m_kept = true;
      m_mode = mode;
      return;
    }
    if (modeset || !(mode == m_mode))
      m_kept = false;
  }

  //! the output was hidden or the device lost: nothing is known of what goes out
  void Lost() { m_kept = false; }

  bool Kept(const Mode& now) const { return m_kept && now.crtc != 0 && now == m_mode; }

private:
  bool m_kept = false;
  Mode m_mode;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
