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
 * \brief Hades: Kodi's "Use limited colour range (16-235)" made by the driver where the connector
 *        has the "Broadcast RGB" property, so that the range is compressed once
 *
 * Kodi makes limited range by drawing everything in 16-235 (its GUI shaders, the video's shaders,
 * the GUI composed over HDR, the DRM PRIME renderer: all of them ask UseLimitedColor()). The
 * drivers with "Broadcast RGB" compress the range themselves at "Automatic" in some modes:
 * - i915 and xe (intel_hdmi_limited_color_range(), intel_dp_limited_color_range()): limited range
 *   on every CTA mode of an HDMI sink but 640x480, whether the sink can select the range or not;
 * - amdgpu (Linux 7.3 with linux-9944 and linux-9955, rgb_output_is_limited_range()): limited
 *   range on the CTA modes of an HDMI sink that cannot select the range (no QS), full range on one
 *   that can, such as the LG C5.
 * With Kodi's setting on, the picture was then compressed twice on Intel at every TV mode (raised
 * blacks, dull whites), and twice on AMD for a TV without QS; on AMD with a TV with QS it went out
 * in 16-235 while the AVI InfoFrame said full range. Only RGB is concerned: the drivers make their
 * YCbCr output limited range from the full range of the framebuffer, so Kodi's 16-235 was
 * compressed twice there too (HDR in YCbCr 4:2:0 or 4:2:2, linux-9939 to linux-9945).
 *
 * Where the connector has the property with its "Limited 16:235" value, Kodi's setting asks the
 * driver for it, and Kodi draws full range once the kernel has it (KodiCompresses()): the driver
 * compresses everything on the output once (planes, cursor, the console after Kodi), and its AVI
 * InfoFrame says limited range where the sink can be told. With the setting off the property is
 * not touched (today's output), but where Kodi itself left it at "Limited 16:235" (the setting
 * was on), or at its "Full" (below): it goes back to "Automatic". A change of it needs a mode set
 * (i915 makes one of it, intel_digital_connector_atomic_check()): it goes in a commit that allows
 * one, never while a video plays unless the video makes one anyway, and never in a commit whose
 * request has the property already (native Dolby Vision, whose transport sets "Full" and puts back
 * what it found; the clean-up of a session that ended with it). A commit with it that the driver
 * refuses is asked again with the next mode set, REFUSALS times (Requests).
 *
 * Where the driver refused "Limited 16:235" REFUSALS times, Kodi compresses the range itself, and
 * with the setting on it asks for "Full" in its place: at "Automatic" the driver would compress
 * Kodi's 16-235 again (i915 and xe at every TV mode, amdgpu at those of a display without QS: the
 * raised blacks the setting was turned on to avoid), while at "Full" it sends the picture as Kodi
 * draws it, so that the range is compressed once, by Kodi. A display that cannot select the range
 * takes a TV mode as limited, as it should; one that can is told full range then, and shows Kodi's
 * 16-235 so unless its black level is set to limited, which is what it showed at "Automatic" too
 * (nvidia-drm: "Full" is "Automatic", full range). "Full" has REFUSALS of its own: where the driver
 * refuses it too, or has no "Full", Kodi makes the range itself on that output with the property as
 * the kernel has it, as before (fail closed, said in the log).
 *
 * Who compresses follows what the kernel has, not the setting of the moment (Settled()): a change
 * of the setting that waits for a mode set (a video plays) changes nothing until the kernel has its
 * value. Kodi's GUI shaders ask UseLimitedColor() with each frame and the video's renderer when it
 * opens: following the setting, the menus over the video were compressed a second time (Intel, a
 * TV mode at "Automatic") until the video ended, or not at all.
 *
 * nvidia-drm has the property with Hades' drivers (nvidia-open-kernel-modules-9056,
 * nvidia-legacy-open-9067: "Limited 16:235" makes NVKMS compress the range of the head and say so in
 * the AVI InfoFrame; never with the Dolby VSIF, whatever the property says); a driver without it:
 * Kodi makes the range there, as before.
 *
 * Nothing of DRM is here: a test runs it on the host (TestRgbRange.cpp).
 */
class CRgbRange
{
public:
  static constexpr const char* PROPERTY = "Broadcast RGB";
  static constexpr const char* AUTOMATIC = "Automatic";
  static constexpr const char* FULL = "Full";
  static constexpr const char* LIMITED = "Limited 16:235";
  //! commits refused with a value in them before Kodi gives that value up on an output
  static constexpr unsigned int REFUSALS = 2;

  //! What the connector offers, and the value the kernel has (the last commit)
  struct Connector
  {
    std::optional<uint64_t> automatic; //!< the value of "Automatic", where the property has it
    std::optional<uint64_t> full; //!< ... of "Full"
    std::optional<uint64_t> limited; //!< ... of "Limited 16:235"
    std::optional<uint64_t> kernel; //!< the value of the property, where the connector has it
  };

  //! What came of Kodi's requests on an output, from one change of the setting (or of the output)
  //! to the next
  struct Requests
  {
    //! commits refused with "Limited 16:235" (the setting on), or with Kodi's own value taken back
    //! to "Automatic" (the setting off)
    unsigned int refused = 0;
    //! commits refused with "Full", asked in place of "Limited 16:235"
    unsigned int fullRefused = 0;
    //! the kernel has "Full" because Kodi asked for it in place of "Limited 16:235" (it is taken
    //! back with the setting off, as Kodi's "Limited 16:235" is)
    bool ownFull = false;

    bool GivenUp() const { return refused >= REFUSALS; }
    bool FullGivenUp() const { return fullRefused >= REFUSALS; }
    //! the setting changed: what it asks for is asked again, whatever the other one met
    void NewSetting()
    {
      refused = 0;
      fullRefused = 0;
    }
  };

  //! The driver compresses the range of the RGB output: the kernel has "Limited 16:235"
  static bool KernelLimits(const Connector& connector)
  {
    return connector.limited && connector.kernel && *connector.kernel == *connector.limited;
  }

  //! The kernel has "Full", and Kodi asked for it in place of "Limited 16:235"
  static bool KernelHasOwnFull(const Connector& connector, const Requests& requests)
  {
    return requests.ownFull && connector.full && connector.kernel &&
           *connector.kernel == *connector.full;
  }

  //! Kodi draws in 16-235 (UseLimitedColor()): its setting (as the kernel has it: Settled()) asks
  //! for limited range, and the driver does not make it on this output
  static bool KodiCompresses(bool setting, const Connector& connector)
  {
    return setting && !KernelLimits(connector);
  }

  //! The value that the property should have (nothing: it is left as the kernel has it)
  static std::optional<uint64_t> Wanted(bool setting,
                                        const Connector& connector,
                                        const Requests& requests)
  {
    if (!connector.kernel || !connector.limited || !connector.automatic)
      return std::nullopt;
    if (setting)
    {
      if (!requests.GivenUp())
        return *connector.limited;
      // the driver refused "Limited 16:235": "Full", so that what Kodi compresses is not compressed
      // again (nothing where the driver refused that too, or has no "Full")
      if (connector.full && !requests.FullGivenUp())
        return *connector.full;
      return std::nullopt;
    }
    // (with the setting off, only Kodi's own values are taken back: "Automatic" and a "Full" that
    // Kodi did not ask for stay)
    if (requests.GivenUp())
      return std::nullopt;
    if (*connector.kernel == *connector.limited || KernelHasOwnFull(connector, requests))
      return *connector.automatic;
    return std::nullopt;
  }

  /*!
   * \brief Hades: the kernel has what the setting asks for, or nothing more is asked of it (the
   *        connector has no property, or the driver refused what it asks): who compresses the range
   *        follows the setting from then on; until then it stays as it was (UseLimitedColor())
   */
  static bool Settled(bool setting, const Connector& connector, const Requests& requests)
  {
    const auto want = Wanted(setting, connector, requests);
    return !want || *want == *connector.kernel;
  }

  /*!
   * \brief Hades: what native Dolby Vision gives the property when it ends, by the setting that the
   *        user has now (they may have changed it meanwhile): what Wanted() says for the value that
   *        the end puts back (connector.kernel is that value: what was found). Nothing: it goes
   *        back as found (the setting agrees, or the driver refused what it asks REFUSALS times).
   */
  static std::optional<uint64_t> AtHandBack(bool setting,
                                            const Connector& connector,
                                            const Requests& requests)
  {
    const auto want = Wanted(setting, connector, requests);
    if (!want || (connector.kernel && *want == *connector.kernel))
      return std::nullopt;
    return want;
  }

  struct Step
  {
    std::optional<uint64_t> value; //!< to add to the request of this commit
    bool allowModeset = false; //!< this commit is made one that allows a mode set, for it
  };

  /*!
   * \brief What the request of this commit carries: requests, what came of Kodi's requests on this
   *        output; transport, native Dolby Vision has the output; inRequest, the request has the
   *        property already; modesetPending, the commit allows a mode set already; videoPlays, a
   *        video plays (no mode set is made for it then)
   */
  static Step Stage(bool setting,
                    const Connector& connector,
                    const Requests& requests,
                    bool transport,
                    bool inRequest,
                    bool modesetPending,
                    bool videoPlays)
  {
    const auto want = Wanted(setting, connector, requests);
    if (!want || *want == *connector.kernel || transport || inRequest)
      return {};
    if (!modesetPending && videoPlays)
      return {};
    return {want, !modesetPending};
  }

  enum class Outcome
  {
    NONE, //!< the commit did not carry it
    TAKEN, //!< the kernel has it
    REFUSED, //!< the commit was refused (or went out with the request before it)
    PENDING, //!< the commit did not go out yet
  };

  //! What came of a commit that carried staged (the kernel has kernel after it)
  /*!
   * \brief Hades: whether a request that carries "Broadcast RGB" (asked) changes what the kernel
   *        has (kernel, as Kodi read or committed it): such a commit has to allow a mode set. The
   *        drivers set mode_changed for a change of it (i915 and xe in
   *        intel_digital_connector_atomic_check(), nvidia-drm with nvidia-open-kernel-modules-9056
   *        and nvidia-legacy-open-9067), and DRM refuses the commit otherwise.
   */
  static bool ChangesRange(std::optional<uint64_t> asked, std::optional<uint64_t> kernel)
  {
    return asked && (!kernel || *asked != *kernel);
  }

  static Outcome AfterCommit(std::optional<uint64_t> staged,
                             std::optional<uint64_t> kernel,
                             bool refused)
  {
    if (!staged)
      return Outcome::NONE;
    if (kernel && *kernel == *staged)
      return Outcome::TAKEN;
    return refused ? Outcome::REFUSED : Outcome::PENDING;
  }

  /*!
   * \brief Hades: what came of a commit (outcome, for staged; connector as the kernel has it
   *        after it) counted in requests. "Full" taken leaves the refusals of "Limited 16:235" as
   *        they are: asking for it again would set a mode for every try.
   */
  static void Count(Outcome outcome,
                    std::optional<uint64_t> staged,
                    const Connector& connector,
                    Requests& requests)
  {
    const bool full = staged && connector.full && *staged == *connector.full;
    if (outcome == Outcome::TAKEN)
    {
      if (full)
      {
        requests.fullRefused = 0;
        requests.ownFull = true;
      }
      else
        requests.refused = 0;
    }
    else if (outcome == Outcome::REFUSED)
    {
      if (full)
        ++requests.fullRefused;
      else
        ++requests.refused;
    }
    // a "Full" that the kernel no longer has is no longer Kodi's
    if (!connector.full || !connector.kernel || *connector.kernel != *connector.full)
      requests.ownFull = false;
  }
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
