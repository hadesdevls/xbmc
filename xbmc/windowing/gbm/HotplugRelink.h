/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

/*
 * Hades: a display that comes back on an HDMI link that the source scrambles, and that nvidia-drm
 * does not set up again.
 *
 * Above a TMDS character rate of 340 MHz (HDMI 2.0) the source scrambles the link and tells the
 * sink so through its SCDC registers (TMDS_Config: scrambling on, bit clock ratio 1/40). A sink
 * that is switched off and on resets those registers, and gives a hot-plug pulse. Until the source
 * writes them again the sink cannot read the link: no picture, while the source and its state are
 * as before. i915 reads TMDS_Config at each hot-plug event and sets the link up again where the
 * sink lost it (intel_hdmi_reset_link(), intel_ddi.c), and amdgpu does a commit for a sink it saw
 * leave (dm_restore_drm_connector_state(); linux-9964 for one that it did not see leave). NVKMS
 * writes them in the closed part of the driver, only when it sets a head up: after such a pulse
 * nvidia-drm sends the event, reads the same EDID and does nothing more. Issue #11 (RTX 3050, LG
 * B7, HDMI-A-3, 3840x2160 at 50 Hz, 594 MHz, scrambled): no picture after the TV was switched off
 * and on; the kernel's log and the DRM state the same before and after; a change to 1080p (not
 * scrambled) brought the picture back.
 *
 * So, on nvidia-drm, a hot-plug event after which the display in use is there, with the output on
 * in a mode whose link is scrambled, has the output turned off and on again once, as when the
 * screen is blanked and woken: NVKMS sets the head and the link up from scratch, SCDC included,
 * only where the display lost the setup. Kodi reads TMDS_Config of the display itself, as i915 does,
 * through the i2c adapter that the NVIDIA kernel module registers for the DDC port of the connector
 * (nv-i2c.c: one adapter per I2C port of the GPU, whose transfers its resource manager makes under
 * its own locks, as its reads of the EDID; which one is the connector's is found by the EDID it
 * gives: AdapterOfEdid()). Read only: the offset of a register, then its byte. Where it cannot be
 * read (no adapter, none or two of them giving the display's EDID, a refused transfer) the output
 * is turned off and on as when it is not known whether the display lost it: a picture that was
 * there goes black once, for the time the TV takes to sync again. It is not done:
 * - where the link is not scrambled (at most 340 MHz: the sink needs nothing written);
 * - where the display kept the setup (TMDS_Config has scrambling and the 1/40 ratio on);
 * - where the event is explained by another output of the device, which changed (connected,
 *   disconnected, or another EDID) while the one in use did not, unless the display in use is
 *   known to have lost the setup;
 * - for an event that follows one of these within AFTER_OWN_MS (the sink's own answer to it), nor
 *   twice within SPACING_MS: a display that keeps pulsing cannot keep the output going off;
 * - while native Dolby Vision is on (leaving it turns the output off and on, or sets the mode of
 *   the menus, either of which sets the link up again);
 * - with video/hotplugrelink off in advancedsettings.xml.
 * Pure: a test builds it on the host.
 */
namespace HOTPLUG_RELINK
{
//! after the last hot-plug event of a burst, before the display is looked at
constexpr int64_t SETTLE_MS = 2000;
//! an event this soon after the output was turned off and on is taken as the sink's answer to it
constexpr int64_t AFTER_OWN_MS = 10000;
//! the output is not turned off and on for this reason more often than this
constexpr int64_t SPACING_MS = 30000;
//! HDMI 2.0: above this TMDS character rate the source scrambles the link
constexpr int64_t SCRAMBLED_ABOVE_KHZ = 340000;

//! The DDC addresses and SCDC registers that are read (HDMI 2.0)
constexpr uint8_t EDID_ADDRESS = 0x50;
constexpr uint8_t SCDC_ADDRESS = 0x54;
constexpr uint8_t SCDC_TMDS_CONFIG = 0x20; //!< bit 0 Scrambling_Enable, bit 1 TMDS_Bit_Clock_Ratio
constexpr uint8_t SCDC_SCRAMBLER_STATUS = 0x21; //!< bit 0 Scrambling_Status
constexpr uint8_t SCDC_STATUS_FLAGS_0 = 0x40; //!< bit 0 Clock_Detected, bits 1-3 Ch0-2_Locked

/*!
 * \brief The TMDS character rate of a mode, in kHz: its pixel clock at bpc bits per component in
 * RGB or YCbCr 4:4:4 (8 at least). A mode sent in YCbCr 4:2:0 has half of it, which is not known
 * here: it is counted as at the full rate, which costs, at most, the output turned off and on
 * when that was not needed. A mode sent over FRL is above the limit too, and is set up again
 * the same way (its link is trained again).
 */
inline int64_t TmdsKHz(int64_t clockKHz, int bpc)
{
  return clockKHz * std::max(bpc, 8) / 8;
}

//! What the display's SCDC says of a link that the source scrambles
enum class Sink
{
  UNKNOWN, //!< it could not be read
  KEPT, //!< TMDS_Config has Scrambling_Enable and TMDS_Bit_Clock_Ratio on, as the source wrote them
  LOST, //!< it has not (a sink that was switched off and on has 0)
};

//! What TMDS_Config says of a link above 340 MHz (as i915 compares it: intel_hdmi_reset_link())
inline Sink SinkOf(std::optional<uint8_t> tmdsConfig)
{
  if (!tmdsConfig)
    return Sink::UNKNOWN;
  return (*tmdsConfig & 0x03) == 0x03 ? Sink::KEPT : Sink::LOST;
}

/*!
 * \brief The i2c adapter of the connector: the one whose DDC port gives the display's EDID (its
 *        first 128 bytes, as the EDID property of the connector has them). reads: each adapter
 *        that answered, with what it gave. -1 where none gives it, or more than one (two displays
 *        with the same EDID: which one is the connector's is not known).
 */
inline int AdapterOfEdid(const std::vector<std::pair<int, std::vector<uint8_t>>>& reads,
                         const std::vector<uint8_t>& edid)
{
  if (edid.size() < 128)
    return -1;
  int found = -1;
  for (const auto& [adapter, bytes] : reads)
  {
    if (bytes.size() < 128 || !std::equal(bytes.begin(), bytes.begin() + 128, edid.begin()))
      continue;
    if (found >= 0)
      return -1;
    found = adapter;
  }
  return found;
}

enum class Verdict
{
  NOT_DUE, //!< no hot-plug event since the last look
  LATER, //!< one came less than SETTLE_MS ago
  SETTING_OFF, //!< video/hotplugrelink is off
  NOT_NVIDIA, //!< the driver sets the link up again itself (i915, amdgpu), or has no SCDC
  NOT_HDMI, //!< the connector does not drive its display as HDMI now
  NOT_CONNECTED, //!< the display in use is not there now
  OFF, //!< the output is off (blanked, or meant to be off): its next turning on sets it up
  NOT_SCRAMBLED, //!< at most 340 MHz: nothing to write again
  SINK_KEPT, //!< the display kept the setup that the driver wrote (SCDC)
  ECHO, //!< within AFTER_OWN_MS of the last time: the sink's answer to it
  OTHER_OUTPUT, //!< another output of the device changed and the one in use did not
  TOO_SOON, //!< within SPACING_MS of the last time
  NATIVE_DV, //!< native Dolby Vision is on: its end sets the link up again
  RELINK, //!< the output is turned off and on again
};

struct Facts
{
  bool due = false; //!< a hot-plug event of the device in use came since the last look
  int64_t sinceHotplugMs = 0; //!< since the last of them
  bool setting = true; //!< video/hotplugrelink
  bool nvidia = false; //!< the device is driven by nvidia-drm
  bool drivenAsHdmi = false; //!< NVIDIA_DUAL_MODE::DrivenAsHdmi()
  bool connected = false; //!< the display in use is there, as the kernel says after a probe
  bool on = false; //!< Kodi has the output on and the kernel says that its CRTC is active
  int64_t tmdsKHz = 0; //!< TmdsKHz() of the mode on the output
  Sink sink = Sink::UNKNOWN; //!< what its SCDC says (read only where it can change the verdict)
  bool otherOutputChanged = false; //!< another output of the device changed since the last look
  int64_t sinceRelinkMs = -1; //!< since the output was last turned off and on for this; -1: never
  bool nativeDV = false; //!< native Dolby Vision is on (not the menus in Dolby Vision)
};

inline Verdict Decide(const Facts& f)
{
  if (!f.due)
    return Verdict::NOT_DUE;
  if (f.sinceHotplugMs < SETTLE_MS)
    return Verdict::LATER;
  if (!f.setting)
    return Verdict::SETTING_OFF;
  if (!f.nvidia)
    return Verdict::NOT_NVIDIA;
  if (!f.drivenAsHdmi)
    return Verdict::NOT_HDMI;
  if (!f.connected)
    return Verdict::NOT_CONNECTED;
  if (!f.on)
    return Verdict::OFF;
  if (f.tmdsKHz <= SCRAMBLED_ABOVE_KHZ)
    return Verdict::NOT_SCRAMBLED;
  if (f.sink == Sink::KEPT)
    return Verdict::SINK_KEPT;
  if (f.sinceRelinkMs >= 0 && f.sinceRelinkMs < AFTER_OWN_MS)
    return Verdict::ECHO;
  if (f.otherOutputChanged && f.sink != Sink::LOST)
    return Verdict::OTHER_OUTPUT;
  if (f.sinceRelinkMs >= 0 && f.sinceRelinkMs < SPACING_MS)
    return Verdict::TOO_SOON;
  if (f.nativeDV)
    return Verdict::NATIVE_DV;
  return Verdict::RELINK;
}

//! Whether the display's SCDC is read for this verdict: only where what it says can change it
inline bool ScdcWanted(Verdict v)
{
  return v == Verdict::RELINK || v == Verdict::OTHER_OUTPUT;
}

//! For the log: why nothing is done (nullptr for NOT_DUE, LATER and RELINK)
inline const char* Why(Verdict v)
{
  switch (v)
  {
    case Verdict::SETTING_OFF:
      return "video/hotplugrelink is off in advancedsettings.xml";
    case Verdict::NOT_NVIDIA:
      return "the driver sets the link up again itself";
    case Verdict::NOT_HDMI:
      return "the connector does not drive its display as HDMI";
    case Verdict::NOT_CONNECTED:
      return "the display is not there now";
    case Verdict::OFF:
      return "the output is off: turning it on sets the link up";
    case Verdict::NOT_SCRAMBLED:
      return "the link of the mode is not scrambled (340 MHz or less): the display needs nothing "
             "written again";
    case Verdict::SINK_KEPT:
      return "the display kept the scrambling setup that the driver wrote";
    case Verdict::ECHO:
      return "it came within 10 s of the output turned off and on for the event before: the "
             "display's answer to that";
    case Verdict::OTHER_OUTPUT:
      return "another output of the graphics card changed and this one did not: the event is "
             "taken as that output's";
    case Verdict::TOO_SOON:
      return "the output was turned off and on for this less than 30 s ago";
    case Verdict::NATIVE_DV:
      return "native Dolby Vision is on: leaving it sets the link up again";
    default:
      return nullptr;
  }
}

//! Whether the verdict is told at INFO (the way that was taken where the link was scrambled)
inline bool TellsAtInfo(Verdict v)
{
  return v == Verdict::SINK_KEPT || v == Verdict::ECHO || v == Verdict::OTHER_OUTPUT ||
         v == Verdict::TOO_SOON || v == Verdict::NATIVE_DV;
}
} // namespace HOTPLUG_RELINK
