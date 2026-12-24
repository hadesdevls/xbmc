/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <future>
#include <optional>
#include <string>
#include <utility>
#include <vector>

/*
 * Hades: a display that comes back on an HDMI link that the source scrambles or trains, and that
 * nvidia-drm does not set up again.
 *
 * Above a TMDS character rate of 340 MHz (HDMI 2.0) the source scrambles the link and tells the
 * sink so through its SCDC registers (TMDS_Config: scrambling on, bit clock ratio 1/40); over FRL
 * (HDMI 2.1) the source trains the link at the rate that it writes there (Config_1: FRL_Rate). A
 * sink that is switched off and on resets those registers, and gives a hot-plug pulse. Until the
 * source writes them again the sink cannot read the link: no picture, while the source and its
 * state are as before. i915 reads TMDS_Config at each hot-plug event and sets the link up again
 * where the sink lost it (intel_hdmi_reset_link(), intel_ddi.c), and amdgpu does a commit for a
 * sink it saw leave (dm_restore_drm_connector_state(); linux-9937 for one that it did not see
 * leave). NVKMS writes them in the closed part of the driver, only when it sets a head up: after
 * such a pulse nvidia-drm sends the event, reads the same EDID and does nothing more. Issue #11
 * (RTX 3050, LG B7, HDMI-A-3, 3840x2160 at 50 Hz, 594 MHz, scrambled): no picture after the TV was
 * switched off and on; the kernel's log and the DRM state the same before and after; a change to
 * 1080p (not scrambled) brought the picture back.
 *
 * So, on nvidia-drm, a hot-plug event after which the display in use is there, with the output on
 * in a mode whose link is scrambled or trained, has the output turned off and on again once, as
 * when the screen is blanked and woken: NVKMS sets the head and the link up from scratch, SCDC
 * included, only where the display lost the setup. What the link is, nvidia-drm says
 * (NV_OUTPUT_LINK: TMDS with or without scrambling, FRL at its rate, the pixel format: LinkOf());
 * where it does not, it is told from the mode (TmdsKHz()). Kodi reads the display's SCDC itself,
 * as i915 does, through the i2c adapter that the NVIDIA kernel module registers for the DDC port of
 * the connector, which nvidia-drm names (NV_DDC_I2C_PORT; nv-i2c.c: one adapter per I2C port of the
 * GPU, whose transfers its resource manager makes under its own locks, as its reads of the EDID),
 * off the thread that draws, and no other bus of the card; that the port is the connector's is
 * checked by the EDID that it gives (AdapterOfEdid()). Read only: the offset of a register, then
 * its byte. Where it cannot be read the output is turned off and on as when it is not known whether
 * the display lost it. It is not done:
 * - where the link is neither scrambled nor trained (TMDS at 340 MHz or less, a mode in YCbCr
 *   4:2:0 counted at its own rate: the sink needs nothing written), or is DisplayPort;
 * - where the display kept the setup (TMDS_Config with scrambling and the 1/40 ratio on; over FRL,
 *   an FRL_Rate other than 0) and, over TMDS, locks onto the link: a display whose TMDS_Config has
 *   the setup while its Status_Flags_0 says no clock, or a channel not locked, does not read the
 *   link, and is set up again (SinkOf(); issue #24 below);
 * - where the event is explained by another output of the device, which changed (connected,
 *   disconnected, or another EDID) while the one in use did not, unless the display in use is
 *   known to have lost the setup;
 * - for an event that follows one of these within AFTER_OWN_MS (the sink's own answer to it), nor
 *   twice within SPACING_MS: a display that keeps pulsing cannot keep the output going off;
 * - while native Dolby Vision is on, unless the display says twice, CONFIRM_MS apart, that it does
 *   not read the link (LOST or NOT_LOCKED). A video paused at 2160p50 or 60 while the TV was turned
 *   off and on stayed without a picture until it ended, whose restoration sets the link up. Such a
 *   display has native output left and entered again (Verdict::RELINK_NATIVE, CNativeRelink). A
 *   display that kept the link, or whose SCDC cannot be read, has nothing done to it;
 * - with video/hotplugrelink off in advancedsettings.xml.
 *
 * The SCDC of the display in use is read first, on its own (FirstLook()). A display that kept the
 * link needs nothing else, and one whose link has nothing written to it needs no look at all. The
 * outputs of the card are probed only for a display that lost the link or does not say:
 * nvidia-drm asks every display again under the lock that the commit of a frame takes too, and with
 * five connectors a film stood still for 224 to 300 ms about 2.3 s after its change of mode, when an
 * LG C5 sends its hot-plug. What the probe also gave, the other outputs as they are now for the next
 * event, is taken again once nothing plays (OutputsRefreshed()).
 * Pure: a test builds it on the host (tools/regress/kodi-host/output/presfix/relink_test.cpp).
 *
 * Issue #24 (2026-11-13, the RTX 3050 and LG B7 of issue #11): the "No Signal" after the TV was
 * turned off and on came back with 1.0. What decides here is as it was in 1.0 RC6, which fixed it
 * for that TV; the NVIDIA driver is what changed on the way (620.70.06 in 1.0, 615.78.08 in 1.0 RC6
 * to 1.0 RC8). A driver that writes TMDS_Config again by itself after the pulse, without the
 * display locking onto the link, made the verdict SINK_KEPT and nothing was done: whether 620 does
 * is not known (its SCDC writes are in the closed part). So the display's Status_Flags_0, which
 * Kodi reads already (for the log, and for HDR of more than 8 bits: HDR_MORE_BITS::LockOf()),
 * decides too: a display that has the setup and has no clock, or a channel not locked, on a
 * scrambled link (HDMI 2.0 has the sink fill them in there) is NOT_LOCKED, and the output is set up
 * again as for one that lost it. A display that shows the picture has the clock and the three
 * channels locked: nothing changes there.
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
//! ... and above this one TMDS cannot carry it: HDMI 2.1 sends it over FRL
constexpr int64_t TMDS_MAX_KHZ = 600000;
//! while native Dolby Vision is on, a display that does not read the link is read again after this
constexpr int64_t CONFIRM_MS = 500;
//! native Dolby Vision left for the link enters again this long after the ordinary output is back
constexpr int64_t REENTER_MS = 2000;
//! a probe of the outputs after an event (on a thread of its own: OffFrame) that took this long or
//! longer, about a frame at 24 Hz (41.7 ms), is said at INFO where it took longer than any before;
//! the others at DEBUG
constexpr int64_t PROBE_TELL_MS = 40;

/*!
 * Work of the look after a hot-plug event that can block (the probe of the outputs, which
 * nvidia-drm answers by asking each display for its state and EDID again, tens of milliseconds a
 * display; the read of the display's SCDC over its DDC bus), done on a thread of its own: a later
 * frame takes its answer once it is there, and no frame waits for it. The thread that draws starts
 * it and takes its answer; nothing else touches it.
 */
template<typename T>
class OffFrame
{
public:
  //! Starts work() on a thread of its own (std::system_error where none can be started: nothing
  //! is in flight then)
  template<typename F>
  void Start(F&& work)
  {
    m_at = std::chrono::steady_clock::now();
    m_answer = std::async(std::launch::async, std::forward<F>(work));
  }
  //! Whether work was started and its answer not taken yet
  bool InFlight() const { return m_answer.valid(); }
  //! Its answer once it is there, and how long it took; nothing while it is not there or nothing
  //! is in flight (it never waits)
  std::optional<T> Take(int64_t& tookMs)
  {
    if (!m_answer.valid() ||
        m_answer.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
      return std::nullopt;
    tookMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now() - m_at)
                 .count();
    return m_answer.get();
  }

private:
  std::future<T> m_answer;
  std::chrono::steady_clock::time_point m_at{};
};

//! The DDC addresses and SCDC registers that are read (HDMI 2.0 and 2.1)
constexpr uint8_t EDID_ADDRESS = 0x50;
constexpr uint8_t SCDC_ADDRESS = 0x54;
constexpr uint8_t SCDC_TMDS_CONFIG = 0x20; //!< bit 0 Scrambling_Enable, bit 1 TMDS_Bit_Clock_Ratio
constexpr uint8_t SCDC_SCRAMBLER_STATUS = 0x21; //!< bit 0 Scrambling_Status
constexpr uint8_t SCDC_CONFIG_1 = 0x31; //!< bits 3:0 FRL_Rate (0: TMDS), bits 7:4 FFE_Levels
constexpr uint8_t SCDC_STATUS_FLAGS_0 = 0x40; //!< bit 0 Clock_Detected, bits 1-3 Ch0-2_Locked
//! nvidia-drm's NV_DDC_I2C_PORT where the connector has no DDC port that it knows
constexpr uint64_t NO_DDC_PORT = 255;

//! What the link of the output is (NV_OUTPUT_LINK of nvidia-drm, LinkOf())
enum class Link
{
  UNKNOWN, //!< not said (a driver without it, or nothing driven)
  TMDS, //!< TMDS without scrambling
  TMDS_SCRAMBLED, //!< TMDS above 340 MHz, or scrambled at less where the display asks for it
  FRL, //!< HDMI 2.1 FRL
  DP, //!< DisplayPort
};

//! The pixel format of the output (NV_OUTPUT_LINK, bits 16-23)
enum class Format
{
  RGB = 0,
  YCBCR444 = 1,
  YCBCR422 = 2,
  YCBCR420 = 3,
};

//! NV_OUTPUT_LINK: bits 0-7 the kind (1 TMDS, 2 TMDS scrambled, 3 FRL, 4 DisplayPort), bits 8-15
//! the FRL rate (1..6), bits 16-23 the pixel format; 0, or no value: not said
inline Link LinkOf(std::optional<uint64_t> value)
{
  if (!value)
    return Link::UNKNOWN;
  switch (*value & 0xff)
  {
    case 1:
      return Link::TMDS;
    case 2:
      return Link::TMDS_SCRAMBLED;
    case 3:
      return Link::FRL;
    case 4:
      return Link::DP;
    default:
      return Link::UNKNOWN;
  }
}
inline unsigned int FrlRateOf(std::optional<uint64_t> value)
{
  return value ? static_cast<unsigned int>((*value >> 8) & 0xff) : 0;
}
//! The lanes of an FRL rate (FrlRateOf(): 1 to 6, HDMI 2.1) and the Gb/s of each: 3 at 3, 3 at 6,
//! 4 at 6, 4 at 8, 4 at 10, 4 at 12; {0, 0} for another
inline std::pair<unsigned int, unsigned int> FrlLanesAndGbps(unsigned int rate)
{
  static const std::pair<unsigned int, unsigned int> rates[] = {{3, 3}, {3, 6},  {4, 6},
                                                                {4, 8}, {4, 10}, {4, 12}};
  return rate >= 1 && rate <= 6 ? rates[rate - 1] : std::pair<unsigned int, unsigned int>{0, 0};
}
inline std::optional<Format> FormatOf(std::optional<uint64_t> value)
{
  if (!value || LinkOf(value) == Link::UNKNOWN)
    return std::nullopt;
  const unsigned int format = static_cast<unsigned int>((*value >> 16) & 0xff);
  if (format > 3)
    return std::nullopt;
  return static_cast<Format>(format);
}
inline const char* Name(Link link)
{
  switch (link)
  {
    case Link::TMDS:
      return "TMDS";
    case Link::TMDS_SCRAMBLED:
      return "TMDS, scrambled";
    case Link::FRL:
      return "FRL";
    case Link::DP:
      return "DisplayPort";
    default:
      return "not said by the driver";
  }
}

/*!
 * \brief The TMDS character rate of a mode, in kHz: its pixel clock at bpc bits per component (8
 *        at least) in RGB or YCbCr 4:4:4; in 4:2:2 the pixel clock whatever the depth (up to 12
 *        bits, carried as 8-bit RGB); in 4:2:0 half of the 4:4:4 rate. Where the format is not
 *        known it is counted as RGB, which costs, at most, the output turned off and on when that
 *        was not needed.
 */
inline int64_t TmdsKHz(int64_t clockKHz, int bpc, std::optional<Format> format = std::nullopt)
{
  const int64_t full = clockKHz * std::max(bpc, 8) / 8;
  if (format == Format::YCBCR422)
    return clockKHz;
  if (format == Format::YCBCR420)
    return full / 2;
  return full;
}

//! What the display's SCDC says of the link that the source sends
enum class Sink
{
  UNKNOWN, //!< it could not be read
  KEPT, //!< the display has the setup that the source wrote (and, over TMDS, locks onto the link)
  LOST, //!< it has not (a sink that was switched off and on has 0)
  NOT_LOCKED, //!< it has the setup of a scrambled TMDS link, but no clock, or a channel not locked
};

//! Whether the display does not read the link as the source sends it (LOST or NOT_LOCKED)
inline bool SinkLost(Sink sink)
{
  return sink == Sink::LOST || sink == Sink::NOT_LOCKED;
}

/*!
 * \brief What the SCDC says: over FRL, FRL_Rate (Config_1, bits 3:0), which is 0 for TMDS and is
 *        the rate that the link was trained at otherwise; over TMDS, TMDS_Config with
 *        Scrambling_Enable and TMDS_Bit_Clock_Ratio both on (as i915 compares it:
 *        intel_hdmi_reset_link()). TMDS_Config says nothing of an FRL link. Where the link is not
 *        said, an FRL_Rate other than 0 is an FRL link that the display kept, and TMDS_Config is
 *        read as for TMDS. Over TMDS, a display with the setup is NOT_LOCKED where its
 *        Status_Flags_0 (statusFlags, where it was read) has Clock_Detected or a Chn_Locked off: it
 *        is asked only of a scrambled link, where HDMI 2.0 has the sink fill them in.
 */
inline Sink SinkOf(Link link,
                   std::optional<uint8_t> tmdsConfig,
                   std::optional<uint8_t> frlRate,
                   std::optional<uint8_t> statusFlags = std::nullopt)
{
  if (link == Link::FRL)
  {
    if (!frlRate)
      return Sink::UNKNOWN;
    return (*frlRate & 0x0f) != 0 ? Sink::KEPT : Sink::LOST;
  }
  if (link == Link::UNKNOWN && frlRate && (*frlRate & 0x0f) != 0)
    return Sink::KEPT;
  if (!tmdsConfig)
    return Sink::UNKNOWN;
  if ((*tmdsConfig & 0x03) != 0x03)
    return Sink::LOST;
  // (Status_Flags_0: bit 0 Clock_Detected, bits 1 to 3 Ch0 to Ch2_Locked; not asked of a link
  // that the driver says is not scrambled, where a display need not fill them in)
  if (link != Link::TMDS && statusFlags && (*statusFlags & 0x0f) != 0x0f)
    return Sink::NOT_LOCKED;
  return Sink::KEPT;
}

/*!
 * \brief That the adapter is the connector's: it gives the display's EDID (its first 128 bytes, as
 *        the EDID property of the connector has them). reads: each adapter that answered, with what
 *        it gave. -1 where none gives it, or more than one.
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

//! What a read of the display's SCDC found (made off the thread that draws), and what to log
struct ScdcRead
{
  Sink sink = Sink::UNKNOWN;
  std::string said;
  std::optional<uint8_t> config; //!< TMDS_Config, where it was read
  std::optional<uint8_t> flags; //!< Status_Flags_0, where it was read (HDR_MORE_BITS::LockOf())
  bool confirmed = false; //!< a second read, CONFIRM_MS after the first, says SinkLost() too
};

/*!
 * \brief The display's SCDC while native Dolby Vision is on: where it says that the display does not
 *        read the link, read again CONFIRM_MS later, and that second read is the answer
 *
 * A display that is waking up can have the setup and no lock yet, and leaving native output costs
 * some seconds of black: one read is not enough for it. read(): a ScdcRead; wait(ms).
 */
template<typename Read, typename Wait>
ScdcRead ReadConfirmed(Read&& read, Wait&& wait)
{
  ScdcRead first = read();
  if (!SinkLost(first.sink))
    return first;
  wait(CONFIRM_MS);
  ScdcRead second = read();
  second.confirmed = SinkLost(second.sink);
  second.said = first.said + "; read again " + std::to_string(CONFIRM_MS) + " ms later: " +
                second.said;
  return second;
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
  NOT_SCRAMBLED, //!< a link with nothing written to the display (TMDS at 340 MHz or less)
  SINK_KEPT, //!< the display kept the setup that the driver wrote (SCDC)
  ECHO, //!< within AFTER_OWN_MS of the last time: the sink's answer to it
  OTHER_OUTPUT, //!< another output of the device changed and the one in use did not
  TOO_SOON, //!< within SPACING_MS of the last time
  NATIVE_DV, //!< native Dolby Vision is on, and the display was not found twice without the link
  NATIVE_ENDED, //!< native Dolby Vision was on when the display was read, and ended meanwhile
  RELINK, //!< the output is turned off and on again
  RELINK_NATIVE, //!< native Dolby Vision is left and entered again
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
  Link link = Link::UNKNOWN; //!< what the driver says the link is (LinkOf())
  int64_t tmdsKHz = 0; //!< TmdsKHz() of the mode on the output (where the link is not said)
  Sink sink = Sink::UNKNOWN; //!< what its SCDC says (read only where it can change the verdict)
  bool otherOutputChanged = false; //!< another output of the device changed since the last look
  int64_t sinceRelinkMs = -1; //!< since the output was last turned off and on for this; -1: never
  bool nativeDV = false; //!< native Dolby Vision is on (not the menus in Dolby Vision)
  bool readInNative = false; //!< native Dolby Vision was on when that read of the display began
  bool lossConfirmed = false; //!< ScdcRead::confirmed of the read that sink comes from
};

//! Whether the link has something written to the display that a display switched off and on loses
inline bool SetUpLink(const Facts& f)
{
  switch (f.link)
  {
    case Link::TMDS_SCRAMBLED:
    case Link::FRL:
      return true;
    case Link::TMDS:
    case Link::DP:
      return false;
    default:
      return f.tmdsKHz > SCRAMBLED_ABOVE_KHZ;
  }
}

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
  if (!f.drivenAsHdmi || f.link == Link::DP)
    return Verdict::NOT_HDMI;
  if (!f.connected)
    return Verdict::NOT_CONNECTED;
  if (!f.on)
    return Verdict::OFF;
  if (!SetUpLink(f))
    return Verdict::NOT_SCRAMBLED;
  if (f.sink == Sink::KEPT)
    return Verdict::SINK_KEPT;
  if (f.sinceRelinkMs >= 0 && f.sinceRelinkMs < AFTER_OWN_MS)
    return Verdict::ECHO;
  if (f.otherOutputChanged && !SinkLost(f.sink))
    return Verdict::OTHER_OUTPUT;
  if (f.sinceRelinkMs >= 0 && f.sinceRelinkMs < SPACING_MS)
    return Verdict::TOO_SOON;
  if (f.nativeDV)
    return SinkLost(f.sink) && f.lossConfirmed ? Verdict::RELINK_NATIVE : Verdict::NATIVE_DV;
  // (what was read is of the link before the one that the end of native output set up)
  if (f.readInNative)
    return Verdict::NATIVE_ENDED;
  return Verdict::RELINK;
}

//! Whether the display's SCDC is read for this verdict: only where what it says can change it
inline bool ScdcWanted(Verdict v)
{
  return v == Verdict::RELINK || v == Verdict::OTHER_OUTPUT || v == Verdict::NATIVE_DV;
}

//! What the look after an event begins with (nvidia-drm)
enum class First
{
  READ, //!< the SCDC of the display in use, and nothing else yet
  PROBE, //!< every output of the card, which holds up the frames meanwhile
  NOTHING, //!< nothing: whatever a probe finds, nothing is done for this event
};

/*!
 * \brief The first step for an event, from what is known without a probe (Facts::connected and
 *        otherOutputChanged are not)
 *
 * NOTHING where the verdict is one that does nothing with the display there, and it does nothing
 * with the display gone either (NOT_CONNECTED). canRead: the DDC port of the connector and the EDID
 * that says that the bus is its own are known.
 */
inline First FirstLook(Facts f, bool canRead)
{
  f.connected = true;
  f.otherOutputChanged = false;
  f.sink = Sink::UNKNOWN;
  if (!ScdcWanted(Decide(f)))
    return First::NOTHING;
  return canRead ? First::READ : First::PROBE;
}

//! Whether that read ends the look: the display answered and kept the link. Any other answer has the
//! outputs probed and the display read again as before, so that nothing is decided on it alone
inline bool ReadIsEnough(Sink sink)
{
  return sink == Sink::KEPT;
}

/*!
 * \brief Whether the outputs are probed now only to know them for the next event: a look since the
 *        last probe went without one, nothing plays and nobody used the remote for IDLE_MS (the
 *        probe holds up a frame of the interface)
 */
constexpr int64_t IDLE_MS = 5000;
inline bool OutputsRefreshed(bool notProbed, bool playing, int64_t idleMs)
{
  return notProbed && !playing && idleMs >= IDLE_MS;
}

/*!
 * \brief Native Dolby Vision left and entered again for a display that lost the link
 *
 * Left as at the end of a video, which on nvidia-drm turns the head off and on with the ordinary
 * signal (COutputHandover, NVIDIA_DUAL_MODE::RestoreRestarts()), and entered again as at the start
 * of one. The head is not turned off and on with the transport left in place: on an HDMI connector
 * no output has gone that way, and the transport must be exact to the bit after it. The two changes
 * of the link are kept REENTER_MS apart, and the second waits until Kodi has told that the display
 * is back: two in a row have hung the display engine of NVKMS.
 *
 * Never half way: while the driver refuses to give the output back, that is asked again (Leaves()),
 * and no frame of native output is drawn meanwhile (Holds()). One that cannot enter again counts as
 * any that cannot start, which ends in the ordinary output.
 */
class CNativeRelink
{
public:
  //! The output was given back to the ordinary one (restored), or the driver refused that
  void Tried(bool restored, int64_t nowMs)
  {
    m_state = restored ? State::WAITS : State::LEAVES;
    m_restoredMs = nowMs;
  }
  //! The output is still to be given back
  bool Leaves() const { return m_state == State::LEAVES; }
  //! Frames of native output are not drawn now. displayLost: Kodi has not told yet that the display
  //! is back after the last change of the output
  bool Holds(int64_t nowMs, bool displayLost) const
  {
    return m_state == State::LEAVES ||
           (m_state == State::WAITS && (displayLost || nowMs - m_restoredMs < REENTER_MS));
  }
  //! Native output began, or ended for another reason
  void Ended() { m_state = State::NONE; }

private:
  enum class State
  {
    NONE,
    LEAVES,
    WAITS,
  };
  State m_state = State::NONE;
  int64_t m_restoredMs = 0;
};

//! For the log: why nothing is done (nullptr for NOT_DUE, LATER, RELINK and RELINK_NATIVE)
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
      return "the link is neither scrambled nor trained (TMDS at 340 MHz or less): the display "
             "needs nothing written again";
    case Verdict::SINK_KEPT:
      return "the display kept the setup of the link that the driver wrote";
    case Verdict::ECHO:
      return "it came within 10 s of the output turned off and on for the event before: the "
             "display's answer to that";
    case Verdict::OTHER_OUTPUT:
      return "another output of the graphics card changed and this one did not: the event is "
             "taken as that output's";
    case Verdict::TOO_SOON:
      return "the output was turned off and on for this less than 30 s ago";
    case Verdict::NATIVE_DV:
      return "native Dolby Vision is on, and the display did not say twice that it lost the link";
    case Verdict::NATIVE_ENDED:
      return "native Dolby Vision ended meanwhile, which set the link up again";
    default:
      return nullptr;
  }
}

//! Whether the verdict is told at INFO (the way that was taken where the link was set up)
inline bool TellsAtInfo(Verdict v)
{
  return v == Verdict::SINK_KEPT || v == Verdict::ECHO || v == Verdict::OTHER_OUTPUT ||
         v == Verdict::TOO_SOON || v == Verdict::NATIVE_DV || v == Verdict::NATIVE_ENDED;
}

/*!
 * \brief Whether the verdict is told at INFO where the event before had another one: the display not
 *        there after the event, the output off, a connector not driven as HDMI, a link with nothing
 *        written to the display
 *
 * They were told at DEBUG only. Issue #24 (2026-11-13): the "No Signal" after the TV was turned
 * off, which 1.0 RC6 had fixed for that RTX 3050 and LG B7, came back with 1.0, and the log at the
 * default level had no line of the hot-plug at all: whether Kodi saw the event, and why it did
 * nothing, could not be told. Once for each change, so that a display that keeps its hot-plug low,
 * or a DisplayPort monitor, fills no log. The verdicts of the build and the driver (SETTING_OFF,
 * NOT_NVIDIA) stay at DEBUG.
 */
inline bool TellsAtInfoOnChange(Verdict v)
{
  return v == Verdict::NOT_HDMI || v == Verdict::NOT_CONNECTED || v == Verdict::OFF ||
         v == Verdict::NOT_SCRAMBLED;
}

//! The level of a verdict: INFO for TellsAtInfo(), and for TellsAtInfoOnChange() where it is not the
//! verdict of the event before (before: that one; none for the first event)
inline bool AtInfo(Verdict v, std::optional<Verdict> before)
{
  return TellsAtInfo(v) || (TellsAtInfoOnChange(v) && before != v);
}
} // namespace HOTPLUG_RELINK
