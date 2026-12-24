/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

/*!
 * \brief How the display is looked at when a video starts, and what the EDID that the look finds
 *        changes (CWinSystemGbm::CheckDisplayChange())
 *
 * Kodi read the display's EDID once, when it started. Since 1.0 RC1 a display that offered Dolby
 * Vision in the session, or one after a failure of native output, is probed again when each video
 * starts (never in the middle of one): its driver reads its state and its EDID again. Any other
 * display was not looked at again, so that nothing changed for a display without Dolby Vision. A
 * TV whose EDID had no Dolby Vision block when Kodi started, or that had none or one that could
 * not be read (the PC started while the TV was off, or with an input setting that hides it: Deep
 * Colour off, a receiver in standby), stayed without native Dolby Vision, and with the HDR of that
 * EDID, until Kodi was started again.
 *
 * Now every display is looked at when a video starts:
 * - probed, as before, where it offered Dolby Vision in the session or native output failed,
 *   and after a hot-plug event of its device since the last look (a TV that is turned on, or
 *   whose EDID changes, raises one: nvidia-drm has the new EDID only once it is probed);
 * - otherwise by the EDID that the kernel has now, without a probe: nothing is asked of the
 *   display (no read over its DDC line), and the cost is a call to the kernel and a comparison of
 *   the bytes.
 * Another EDID that can be read replaces the display information of the decisions of Dolby Vision
 * and, from now on, of HDR: both are of the display that is there. None, or one that cannot be
 * read (a TV that wakes up), replaces nothing, so that HDR10 is never lost to a read at the wrong
 * moment (what an earlier version found with a probe of every display); a display that is probed
 * then has no native output in this video, as before.
 *
 * Only what is decided is here, with nothing of DRM in it, so that it can be tested by itself.
 */
class CDisplayLook
{
public:
  enum class Read
  {
    PROBE, //!< the driver reads the display again (drmModeGetConnector())
    CURRENT, //!< what the kernel has (drmModeGetConnectorCurrent()): no read of the display
  };

  //! \param dvSeen a display that offered Dolby Vision was seen in this session
  //! \param dvDisabled native output is disabled after a failure
  //! \param hotplug a hot-plug event of the device came since the last look
  //! \param baseCopy (Hades) the EDID known has a copy of its block 0 and was not probed again for
  //!        it (CDisplayInfo::BaseBlockCopy()): it was not read whole, and is probed once more
  static Read HowToRead(bool dvSeen, bool dvDisabled, bool hotplug, bool baseCopy = false)
  {
    return dvSeen || dvDisabled || hotplug || baseCopy ? Read::PROBE : Read::CURRENT;
  }

  //! What a look that found an EDID changes
  struct Outcome
  {
    bool adopt = false; //!< the EDID replaces the display information (Dolby Vision and HDR)
    bool unread = false; //!< native output waits for a later video: the EDID was not read
    bool read = false; //!< the EDID was read (the one known, or one adopted)
  };

  /*!
   * \param how how it was looked at
   * \param empty the look found no EDID
   * \param same it is the one known (the bytes are the same)
   * \param parsed it is another one, and it can be read (CDisplayInfo::Create() gave one)
   */
  static Outcome Of(Read how, bool empty, bool same, bool parsed)
  {
    Outcome outcome;
    if (!empty && same)
    {
      outcome.read = true;
      return outcome;
    }
    if (!empty && parsed)
    {
      outcome.adopt = true;
      outcome.read = true;
      return outcome;
    }
    // No EDID, or one that cannot be read: nothing is replaced. A display that is probed has no
    // native output in this video (it may be waking up); one that is not was not asked anything.
    outcome.unread = how == Read::PROBE;
    return outcome;
  }
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
