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
 * \brief Hades: Kodi's "Colour range" (Auto, Full, Limited; Kodi's "Use limited colour range
 *        (16-235)" before) made by the driver where the connector has the "Broadcast RGB" property,
 *        so that the range is compressed once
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
 * The setting has three values since Kodi's b4fd1ce (videoscreen.colorrange): Limited is the "Use
 * limited colour range" above; Auto is that setting off; Full asks the driver for its "Full" (full
 * range, and an AVI InfoFrame that says so where the sink can be told), which Kodi takes back to
 * "Automatic" with Auto as it does its "Limited 16:235", and gives up after REFUSALS refusals (Kodi
 * draws full range all along). Kodi's boolean setting becomes Limited once (Migrated()).
 *
 * While the output signals HDR the range may be another one (videoscreen.hadeshdrrange, Same as for
 * SDR by default): some TVs take the range of an HDR signal otherwise than that of an SDR one (issue
 * #79). It goes in the commit that starts the HDR signalling, which is a mode set, and the range of
 * SDR comes back in the one that ends it. Kodi never compresses the range for it: where the driver
 * does not make it (no property, "Limited 16:235" or "Full" refused REFUSALS times), HDR goes out
 * with the range of SDR, so that the picture and what the display is told always agree. HDR over the
 * tunnel and native Dolby Vision keep the range of their transport (ChoiceNow()).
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

  //! The colour range that the user chose (videoscreen.colorrange, with the values of its setting)
  enum class Choice
  {
    AUTO = 0, //!< as the driver chooses: only Kodi's own values are taken back to "Automatic"
    FULL = 1, //!< "Full": full range, and said so where the sink can be told
    LIMITED = 2, //!< limited range (16-235), made by the driver where it can, else by Kodi
  };

  //! The choice of a value of the setting (Auto for one that is not a choice)
  static Choice ChoiceOf(int value)
  {
    if (value < static_cast<int>(Choice::AUTO) || value > static_cast<int>(Choice::LIMITED))
      return Choice::AUTO;
    return static_cast<Choice>(value);
  }

  //! Hades: the colour range while the output signals HDR (videoscreen.hadeshdrrange, with the
  //! values of its setting)
  enum class HdrChoice
  {
    SAME = 0, //!< the colour range of SDR
    FULL = 1,
    LIMITED = 2,
  };

  static HdrChoice HdrChoiceOf(int value)
  {
    if (value < static_cast<int>(HdrChoice::SAME) || value > static_cast<int>(HdrChoice::LIMITED))
      return HdrChoice::SAME;
    return static_cast<HdrChoice>(value);
  }

  /*!
   * \brief Hades: what the colour range becomes at a start where Kodi's boolean "Use limited colour
   *        range" (legacyLimited) may still be on: Limited where the colour range is still at its
   *        default (choiceIsDefault), else as it is. The caller turns the boolean off either way, or
   *        choosing Auto later would be undone by the next start.
   */
  static Choice Migrated(bool legacyLimited, bool choiceIsDefault, Choice current)
  {
    return legacyLimited && choiceIsDefault ? Choice::LIMITED : current;
  }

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
    //! commits refused with "Limited 16:235" (Limited), or with Kodi's own value taken back to
    //! "Automatic" (Auto)
    unsigned int refused = 0;
    //! commits refused with "Full" (Full, or Limited in place of "Limited 16:235")
    unsigned int fullRefused = 0;
    //! the kernel has "Full" because Kodi asked for it (Full, or Limited in place of "Limited
    //! 16:235"): it is taken back with Auto, as Kodi's "Limited 16:235" is
    bool ownFull = false;
    //! commits refused with the range of HDR in them, where it is not that of SDR
    unsigned int hdrRefused = 0;

    bool HdrGivenUp() const { return hdrRefused >= REFUSALS; }
    bool GivenUp() const { return refused >= REFUSALS; }
    bool FullGivenUp() const { return fullRefused >= REFUSALS; }
    //! the choice changed: what it asks for is asked again, whatever the other one met
    void NewSetting()
    {
      refused = 0;
      fullRefused = 0;
      hdrRefused = 0;
    }
  };

  //! The choice that holds for what the output signals
  struct InEffect
  {
    Choice choice = Choice::AUTO;
    bool ofHdr = false; //!< that of HDR, and not the same as that of SDR

    //! Who compresses the range follows this one (UseLimitedColor()): Kodi never does it for the
    //! range of HDR, which is only ever the driver's
    Choice Applied() const { return ofHdr ? Choice::FULL : choice; }
    bool operator==(const InEffect&) const = default;
  };

  /*!
   * \brief Hades: the choice that holds now: the one of HDR (hdrChoice) while the output signals HDR
   *        (hdr), where the driver makes both ranges and Kodi does not compress the range of SDR
   *        itself; else the one of SDR
   */
  static InEffect ChoiceNow(bool hdr,
                            HdrChoice hdrChoice,
                            Choice sdr,
                            const Connector& connector,
                            const Requests& requests)
  {
    if (!hdr || hdrChoice == HdrChoice::SAME || requests.HdrGivenUp() || !HdrChoiceMade(connector))
      return {sdr, false};
    if (sdr == Choice::LIMITED && requests.GivenUp())
      return {sdr, false};
    const Choice choice = hdrChoice == HdrChoice::FULL ? Choice::FULL : Choice::LIMITED;
    return {choice, choice != sdr};
  }

  //! The driver makes both ranges on this connector: the setting of HDR is shown
  static bool HdrChoiceMade(const Connector& connector)
  {
    return connector.automatic && connector.full && connector.limited && connector.kernel;
  }

  //! The driver compresses the range of the RGB output: the kernel has "Limited 16:235"
  static bool KernelLimits(const Connector& connector)
  {
    return connector.limited && connector.kernel && *connector.kernel == *connector.limited;
  }

  //! The kernel has "Full", and Kodi asked for it
  static bool KernelHasOwnFull(const Connector& connector, const Requests& requests)
  {
    return requests.ownFull && connector.full && connector.kernel &&
           *connector.kernel == *connector.full;
  }

  //! Kodi draws in 16-235 (UseLimitedColor()): its choice (as the kernel has it: Settled()) is
  //! Limited, and the driver does not make it on this output
  static bool KodiCompresses(Choice choice, const Connector& connector)
  {
    return choice == Choice::LIMITED && !KernelLimits(connector);
  }

  //! The value that the property should have (nothing: it is left as the kernel has it)
  static std::optional<uint64_t> Wanted(Choice choice,
                                        const Connector& connector,
                                        const Requests& requests)
  {
    if (!connector.kernel || !connector.limited || !connector.automatic)
      return std::nullopt;
    if (choice == Choice::FULL)
    {
      // full range, said so; nothing where the driver refused it REFUSALS times or has no "Full"
      // (Kodi draws full range all the same)
      if (connector.full && !requests.FullGivenUp())
        return *connector.full;
      return std::nullopt;
    }
    if (choice == Choice::LIMITED)
    {
      if (!requests.GivenUp())
        return *connector.limited;
      // the driver refused "Limited 16:235": "Full", so that what Kodi compresses is not compressed
      // again (nothing where the driver refused that too, or has no "Full")
      if (connector.full && !requests.FullGivenUp())
        return *connector.full;
      return std::nullopt;
    }
    // (Auto: only Kodi's own values are taken back; "Automatic", and a "Full" that Kodi did not ask
    // for, stay)
    if (requests.GivenUp())
      return std::nullopt;
    if (*connector.kernel == *connector.limited || KernelHasOwnFull(connector, requests))
      return *connector.automatic;
    return std::nullopt;
  }

  /*!
   * \brief Hades: the kernel has what the choice asks for, or nothing more is asked of it (the
   *        connector has no property, or the driver refused what it asks): who compresses the range
   *        follows the choice from then on; until then it stays as it was (UseLimitedColor())
   */
  static bool Settled(Choice choice, const Connector& connector, const Requests& requests)
  {
    const auto want = Wanted(choice, connector, requests);
    return !want || *want == *connector.kernel;
  }

  /*!
   * \brief Hades: what native Dolby Vision gives the property when it ends, by the choice that the
   *        user has now (they may have changed it meanwhile): what Wanted() says for the value that
   *        the end puts back (connector.kernel is that value: what was found). Nothing: it goes
   *        back as found (the choice agrees, or the driver refused what it asks REFUSALS times).
   *        While native Dolby Vision has the output, its transport sets "Full" whatever the choice
   *        (TransportSpecs.h), and Stage() asks nothing.
   */
  static std::optional<uint64_t> AtHandBack(Choice choice,
                                            const Connector& connector,
                                            const Requests& requests)
  {
    const auto want = Wanted(choice, connector, requests);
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
  static Step Stage(Choice choice,
                    const Connector& connector,
                    const Requests& requests,
                    bool transport,
                    bool inRequest,
                    bool modesetPending,
                    bool videoPlays)
  {
    const auto want = Wanted(choice, connector, requests);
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
   *        they are: asking for it again would set a mode for every try. A "Full" taken is Kodi's
   *        own (Full, or Limited in place of "Limited 16:235"): Auto takes it back. A refusal of the
   *        range of HDR (ofHdr) says nothing of that of SDR: it has a count of its own.
   */
  static void Count(Outcome outcome,
                    std::optional<uint64_t> staged,
                    const Connector& connector,
                    Requests& requests,
                    bool ofHdr = false)
  {
    const bool full = staged && connector.full && *staged == *connector.full;
    if (outcome == Outcome::TAKEN)
    {
      if (ofHdr)
        requests.hdrRefused = 0;
      else if (full)
        requests.fullRefused = 0;
      else
        requests.refused = 0;
      if (full)
        requests.ownFull = true;
    }
    else if (outcome == Outcome::REFUSED)
    {
      if (ofHdr)
        ++requests.hdrRefused;
      else if (full)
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
