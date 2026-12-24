/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace KODI::WINDOWING::GBM
{

/*!
 * \brief Hades: Dolby Vision through a DisplayPort to HDMI converter: the one that some boards have
 *        between the graphics port and their HDMI socket, or the one of an adapter or a USB-C hub
 *        (i915 and xe: linux-9976 to 9978, linux-9890, which finds it by the port's DPCD, and
 *        linux-9900 and 9901, the LSPCON; amdgpu: linux-9831; the identity of the converter, the
 *        same in every driver: linux-9830)
 *
 * Such a port is a DisplayPort connector for the driver, not an HDMI one, and native output was
 * offered on HDMI connectors only. The kernel gives a DisplayPort connector of a port that can
 * carry the tunnel through a converter the tunnel property (DVBRIDGE_DV_STANDARD_LAB) and
 * DVBRIDGE_DV_CONVERTER, read only, with what it found behind the port: no converter that it
 * takes, a converter that nobody has seen carry the Dolby vendor InfoFrame, a board or a converter
 * that is on its lists of those where that was seen working, or every converter taken as verified
 * on the command line (i915.dv_pcon=1, amdgpu.dvbridge_pcon=1). A converter that does not carry
 * the vendor InfoFrame leaves the display without Dolby Vision, or without a picture, so the
 * default is to offer it only where somebody has seen it work (the list is the kernel's); the user
 * can ask for it anywhere (videoscreen.hadesdvconverter) or turn it off where the board is on the
 * list.
 *
 * The kernel also gives who the converter is (DVBRIDGE_DV_CONVERTER_ID: where it is, its maker's
 * OUI, its device identification, its hardware and firmware revisions, and the capabilities that
 * the DPCD of the port declares, which tell apart two converters that say the same of themselves,
 * or nothing: linux-9887). Where nobody has seen a converter carry the vendor InfoFrame, the user
 * can test it (videoscreen.hadesdvconvertertest): a Dolby Vision test pattern goes through it, and a
 * question that goes away by itself after 15 seconds asks whether it shows. Only a Yes counts. The
 * answer is kept by that identity and the display's EDID, and Automatic then offers the tunnel
 * through that converter to that display: another chip, another firmware, or another display, is
 * another test.
 *
 * Nothing of DRM is here: a test runs it on the host.
 */
namespace DV_CONVERTER
{

constexpr std::string_view PROPERTY = "DVBRIDGE_DV_CONVERTER";
//! Who the converter is: a blob of ID_SIZE bytes, read only (drm_dvbridge_pcon.h of linux-9830,
//! with the capabilities of linux-9887)
constexpr std::string_view ID_PROPERTY = "DVBRIDGE_DV_CONVERTER_ID";
constexpr size_t ID_SIZE = 47;
//! The format of those bytes that this reads (their first byte): 2, with the capabilities. The
//! first one, 16 bytes without them, is not read: nothing is kept or found by it
constexpr uint8_t ID_FORMAT = 2;

//! The setting videoscreen.hadesdvconverter
enum class Use
{
  AUTO = 0, //!< a converter on the lists where it was seen working, or tested by the user
  ON = 1, //!< any converter that the kernel takes: the user takes the risk
  OFF = 2, //!< never: as before this existed
};

//! DVBRIDGE_DV_CONVERTER (the enum of the property, the same in every driver)
enum class Verdict : uint64_t
{
  NONE = 0,
  UNLISTED = 1,
  LISTED = 2,
  FORCED = 3,
};

//! What the user found of this converter with this display (the test of it)
enum class Tested
{
  NONE = 0, //!< not tested, or nothing says who the converter or the display is
  WORKS = 1, //!< the user saw the test pattern, and said so
  FAILS = 2, //!< the user did not say so (No, or no answer)
};

inline Use UseOf(int setting)
{
  return setting == 1 ? Use::ON : setting == 2 ? Use::OFF : Use::AUTO;
}

//! What the policy decides for a connector
struct Offer
{
  //! the policy applies at all: a DisplayPort connector that has the property
  bool applies = false;
  //! the tunnel is offered through it (where it applies)
  bool offered = false;
  //! the reason code of the Dolby Vision page of the player information when it is not
  const char* code = "";
  //! ... and in a sentence, for the log
  const char* reason = "";
};

/*!
 * \param use the setting
 * \param displayPort the connector is a DisplayPort one (an HDMI one has no converter in the way)
 * \param verdict the value of DVBRIDGE_DV_CONVERTER, nothing where the connector has no such
 *        property (a kernel without it: what it said before stands, native output on whatever
 *        connector has the tunnel property)
 * \param tested what the user found of this converter with this display
 */
inline Offer Decide(Use use,
                    bool displayPort,
                    const std::optional<uint64_t>& verdict,
                    Tested tested = Tested::NONE)
{
  Offer offer;
  if (!displayPort || !verdict)
    return offer;
  offer.applies = true;
  const auto v = static_cast<Verdict>(*verdict > 3 ? 0 : *verdict);
  if (use == Use::OFF)
  {
    offer.code = "converteroff";
    offer.reason = "Dolby Vision through a display converter is turned off in the settings "
                   "(System > Dolby Vision)";
    return offer;
  }
  if (v == Verdict::NONE)
  {
    offer.code = "converter";
    offer.reason =
        "the display is on a connector that the driver calls DisplayPort, and no "
        "DisplayPort to HDMI converter that the driver takes is behind it (a DisplayPort "
        "display, an adapter to another kind of socket, a converter that the driver trains to "
        "FRL, one behind an MST hub, or no converter); native output needs an HDMI connector or "
        "such a converter";
    return offer;
  }
  if (use == Use::AUTO && v == Verdict::UNLISTED && tested != Tested::WORKS)
  {
    offer.code = "converterunlisted";
    offer.reason =
        tested == Tested::FAILS
            ? "a DisplayPort to HDMI converter is behind this port, and the test of Dolby Vision "
              "through it with this display was not confirmed (Test Dolby Vision through this "
              "converter, System > Dolby Vision); \"Dolby Vision through a display converter\" set "
              "to On tries it anyway"
            : "a DisplayPort to HDMI converter is behind this port (on the board, or in an "
              "adapter or a USB-C hub), and it is not on the lists of those that Dolby Vision was "
              "seen working through; \"Test Dolby Vision through this converter\" or \"Dolby "
              "Vision through a display converter\" set to On (System > Dolby Vision) tries it";
    return offer;
  }
  offer.offered = true;
  return offer;
}

//! What kodi.log says of the way in, for the status of native output
inline std::string Way(Use use,
                       const std::optional<uint64_t>& verdict,
                       Tested tested = Tested::NONE)
{
  if (!verdict)
    return {};
  switch (static_cast<Verdict>(*verdict > 3 ? 0 : *verdict))
  {
    case Verdict::LISTED:
      return ", through a DisplayPort to HDMI converter (one that it was seen working through)";
    case Verdict::FORCED:
      return ", through a DisplayPort to HDMI converter (the kernel takes every converter as "
             "verified: i915.dv_pcon=1 or amdgpu.dvbridge_pcon=1; not tried with this one)";
    case Verdict::UNLISTED:
      if (use == Use::ON)
        return ", through a DisplayPort to HDMI converter (nobody has seen it carry Dolby Vision; "
               "the setting is On, or its test is running)";
      return use == Use::AUTO && tested == Tested::WORKS
                 ? ", through a DisplayPort to HDMI converter (its test with this display was "
                   "confirmed)"
                 : std::string();
    default:
      return {};
  }
}

//! What Automatic does with the converter, for skins (hades.tv.converterdv): listed, forced,
//! tested (the user's test said Yes), failed (it did not), untested; empty where no converter
inline std::string UseText(const std::optional<uint64_t>& verdict, Tested tested)
{
  if (!verdict)
    return {};
  switch (static_cast<Verdict>(*verdict > 3 ? 0 : *verdict))
  {
    case Verdict::LISTED:
      return "listed";
    case Verdict::FORCED:
      return "forced";
    case Verdict::UNLISTED:
      return tested == Tested::WORKS   ? "tested"
             : tested == Tested::FAILS ? "failed"
                                       : "untested";
    default:
      return {};
  }
}

//! DVBRIDGE_DV_CONVERTER_ID, read
struct Identity
{
  //! the bytes are of the format that this reads, and a converter is there
  bool valid = false;
  //! 1 a branch device of the HDMI type, 2 not declared by the port (its DPCD names the display),
  //! 3 the LSPCON of the board
  uint8_t where = 0;
  uint8_t dpcdRevision = 0;
  std::array<uint8_t, 3> oui{};
  std::array<uint8_t, 6> device{};
  uint8_t hardware = 0;
  uint8_t firmwareMajor = 0;
  uint8_t firmwareMinor = 0;
  //! the firmware's tables say that the port is an HDMI one: the converter is on the board
  bool onBoard = false;
  //! the ID_SIZE bytes in hexadecimal, the capabilities with them: what a test is kept by
  std::string key;
};

inline Identity IdentityOf(const std::vector<uint8_t>& blob)
{
  Identity id;
  if (blob.size() != ID_SIZE || blob[0] != ID_FORMAT || blob[1] < 1 || blob[1] > 3)
    return id;
  id.valid = true;
  id.where = blob[1];
  id.dpcdRevision = blob[2];
  for (size_t i = 0; i < id.oui.size(); ++i)
    id.oui[i] = blob[3 + i];
  for (size_t i = 0; i < id.device.size(); ++i)
    id.device[i] = blob[6 + i];
  id.hardware = blob[12];
  id.firmwareMajor = blob[13];
  id.firmwareMinor = blob[14];
  id.onBoard = (blob[15] & 0x01) != 0;
  static constexpr char HEX[] = "0123456789abcdef";
  for (const uint8_t b : blob)
  {
    id.key += HEX[b >> 4];
    id.key += HEX[b & 0x0f];
  }
  return id;
}

/*!
 * \brief A converter that the kernel takes is behind the connector: DVBRIDGE_DV_CONVERTER says
 *        unlisted, listed or taken as verified
 *
 * Through a converter the kernel sends Dolby Vision in its Standard form only. It refuses
 * Low-Latency, the HDMI 1.4b signalling and HDR over the tunnel through every converter, as none
 * of them was seen through one (drm_dvbridge_pcon_refused_why(), linux-9830), but HDR over the
 * tunnel through the LSPCON of the board, which carries the tunnel in its level shifter mode as an
 * HDMI port does (linux-9835). Kodi does not ask for what the kernel refuses there: a display of
 * Low-Latency only, or one that asks for the HDMI 1.4b signalling, is told why (the reason
 * "signalconverter"), one that takes Standard too gets Standard, and HDR goes out as it does
 * without the tunnel.
 */
inline bool Behind(const std::optional<uint64_t>& verdict)
{
  return verdict && *verdict >= static_cast<uint64_t>(Verdict::UNLISTED) &&
         *verdict <= static_cast<uint64_t>(Verdict::FORCED);
}

/*!
 * \brief HDR over the tunnel can be asked for through the connector: no converter is behind it
 *        (Behind()), or the converter is the LSPCON of the board
 * \param readIdentity reads DVBRIDGE_DV_CONVERTER_ID (IdentityOf()), only where a converter is
 *        behind the connector
 */
template<typename ReadIdentity>
bool HdrTunnelThrough(const std::optional<uint64_t>& verdict, ReadIdentity readIdentity)
{
  if (!Behind(verdict))
    return true;
  const Identity id = readIdentity();
  return id.valid && id.where == 3;
}

/*!
 * \brief Who the converter is, in words, for kodi.log and hades.tv.converter: its device
 *        identification as the DPCD has it (the printable characters, up to the first zero), the
 *        maker's OUI, its revisions and where it is; empty where the identity is not valid
 */
inline std::string Describe(const Identity& id)
{
  if (!id.valid)
    return {};
  std::string name;
  for (const uint8_t c : id.device)
  {
    if (c == 0)
      break;
    name += c >= 0x20 && c < 0x7f ? static_cast<char>(c) : '?';
  }
  const char* where = "the LSPCON of the board";
  if (id.where == 1)
    where = id.onBoard ? "on the board" : "in an adapter, a hub or a dock";
  else if (id.where == 2)
    where = "not declared by the port";
  char text[200];
  std::snprintf(text, sizeof(text),
                "%s (OUI %02X-%02X-%02X, hardware %u.%u, firmware %u.%u, DPCD %u.%u, %s)",
                name.empty() ? "no name" : name.c_str(), id.oui[0], id.oui[1], id.oui[2],
                id.hardware >> 4, id.hardware & 0x0fu, static_cast<unsigned int>(id.firmwareMajor),
                static_cast<unsigned int>(id.firmwareMinor), id.dpcdRevision >> 4,
                id.dpcdRevision & 0x0fu, where);
  return text;
}

//! The tests that are kept: the latest ones, one per converter and display
constexpr size_t KEPT_LIMIT = 32;

//! A test that is kept
struct Kept
{
  std::string key; //!< Identity::key: 2 * ID_SIZE hexadecimal digits
  std::string display; //!< the display: the first 16 hexadecimal digits of the SHA-256 of its EDID
  bool works = false;
  int64_t when = 0; //!< seconds since 1970, as the clock had it
};

inline bool IsLowerHex(std::string_view text, size_t size)
{
  if (text.size() != size)
    return false;
  for (const char c : text)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
      return false;
  return true;
}

//! \p kept with \p test, the latest: the one of the same converter and display before it goes,
//! and the oldest beyond KEPT_LIMIT
inline std::vector<Kept> Remember(std::vector<Kept> kept, const Kept& test)
{
  for (auto it = kept.begin(); it != kept.end();)
    it = it->key == test.key && it->display == test.display ? kept.erase(it) : it + 1;
  kept.push_back(test);
  if (kept.size() > KEPT_LIMIT)
    kept.erase(kept.begin(), kept.begin() + static_cast<std::ptrdiff_t>(kept.size() - KEPT_LIMIT));
  return kept;
}

/*!
 * \brief The file of the tests: one a line, "<key> <display> works|fails <when>", the latest last.
 *        A line of another form is left out (a file that someone edited, or that was cut short).
 */
inline std::vector<Kept> ReadKept(std::string_view text)
{
  std::vector<Kept> kept;
  while (!text.empty())
  {
    const size_t end = text.find('\n');
    std::string_view line = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
    std::string_view part[4];
    size_t n = 0;
    while (n < 4 && !line.empty())
    {
      const size_t space = line.find(' ');
      part[n++] = line.substr(0, space);
      line = space == std::string_view::npos ? std::string_view() : line.substr(space + 1);
    }
    if (n != 4 || !line.empty() || !IsLowerHex(part[0], 2 * ID_SIZE) || !IsLowerHex(part[1], 16) ||
        (part[2] != "works" && part[2] != "fails") || part[3].empty() || part[3].size() > 18)
      continue;
    int64_t when = 0;
    bool digits = true;
    for (const char c : part[3])
    {
      if (c < '0' || c > '9')
        digits = false;
      else
        when = when * 10 + (c - '0');
    }
    if (!digits)
      continue;
    kept = Remember(std::move(kept), {std::string(part[0]), std::string(part[1]),
                                      part[2] == "works", when});
  }
  return kept;
}

inline std::string WriteKept(const std::vector<Kept>& kept)
{
  std::string text;
  for (const Kept& k : kept)
    text += k.key + " " + k.display + (k.works ? " works " : " fails ") + std::to_string(k.when) +
            "\n";
  return text;
}

//! What was found of the converter \p key with the display \p display: the latest test of both
inline Tested Recall(const std::vector<Kept>& kept, std::string_view key, std::string_view display)
{
  if (key.empty() || display.empty())
    return Tested::NONE;
  for (auto it = kept.rbegin(); it != kept.rend(); ++it)
    if (it->key == key && it->display == display)
      return it->works ? Tested::WORKS : Tested::FAILS;
  return Tested::NONE;
}

/*!
 * \brief Whether the test of a converter can start, and why not
 * \param verdict DVBRIDGE_DV_CONVERTER now
 * \param id DVBRIDGE_DV_CONVERTER_ID now
 * \param displayKnown the display's EDID was read (what the test is kept by)
 * \param displayTakesStandard the display takes Dolby Vision Standard (its EDID as it reaches the
 *        graphics through the converter)
 * \param playing a video or a song plays
 * \return "" where it can; otherwise "noconverter", "nodisplay", "nodv" or "playing"
 */
inline const char* TestRefused(const std::optional<uint64_t>& verdict,
                               const Identity& id,
                               bool displayKnown,
                               bool displayTakesStandard,
                               bool playing)
{
  if (!verdict || *verdict == 0 || *verdict > 3 || !id.valid)
    return "noconverter";
  if (!displayKnown)
    return "nodisplay";
  if (!displayTakesStandard)
    return "nodv";
  if (playing)
    return "playing";
  return "";
}

//! Snapshot before the first dialog. Even a return to the same sink is a different trial.
struct TestLink
{
  uint32_t connector;
  unsigned int hotplugs;
  uint64_t changes;
  std::string converter;
  std::string display;

  bool Matches(uint32_t port, unsigned int events, uint64_t generation,
               std::string_view key, std::string_view edid) const
  {
    return connector == port && hotplugs == events && changes == generation &&
           !converter.empty() && converter == key && !display.empty() && display == edid;
  }
};

//! The shared dialog may have been replaced or closed while the display was changing.
inline bool TestAnswer(bool sameDialog, int64_t elapsedMs, bool yes, bool no, bool timedOut)
{
  return sameDialog && elapsedMs >= 500 && (timedOut ? !yes : yes != no);
}

inline const char* TestUnavailable(bool property, const std::optional<uint64_t>& verdict,
                                    bool identityProperty, bool identified)
{
  if (!property)
    return "the driver does not expose DVBRIDGE_DV_CONVERTER on this output";
  if (!verdict || *verdict > 3)
    return "the driver did not return a recognized converter status";
  if (!*verdict)
    return "the driver did not identify an eligible active converter on this output";
  if (!identityProperty)
    return "the driver does not expose DVBRIDGE_DV_CONVERTER_ID on this output";
  if (!identified)
    return "the converter identity is missing or unreadable";
  return nullptr;
}

//! The answer of the test: only an explicit Yes, given while native output was on, is a Yes
inline bool TestConfirmed(bool nativeSeen, bool answeredYes, bool canceled)
{
  return nativeSeen && answeredYes && !canceled;
}

} // namespace DV_CONVERTER
} // namespace KODI::WINDOWING::GBM
