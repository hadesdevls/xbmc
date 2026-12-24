/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

/*!
 * \brief Hades: the plan of the speakers of the player information (its Audio page): what is true of
 *        each speaker, from where it is known
 *
 * Each place of the plan shows one of four things, in this order:
 * - sound: the stream's bed or channels use it (passed through to the receiver: what the player says
 *   of the stream, KODI::UTILS::PLAYERINFO::Speakers()), or a channel that Hades sends it (decoded:
 *   the layout that the audio engine's sink was opened with). A filled disc.
 * - objects: Dolby Atmos passed through to a receiver that declares it, which renders the objects to
 *   every speaker it has: a speaker that it declares beyond the bed. A ring in the colour of sound.
 * - declared: the display or receiver declares the speaker, and nothing is sent to it. A grey ring.
 * - nothing known of it: the faint ring of the plan, or nothing.
 *
 * What a display or receiver declares is its Speaker Allocation Data Block (CTA-861), and, where it
 * has them, its Room Configuration Data Block (CTA-861-G 7.5.15: the same three bytes of speakers)
 * and its Speaker Location Data Block (7.5.16: a named place for each speaker), read from the EDID of
 * the display that the sound goes to: the display that Kodi shows on, or another output of the
 * graphics cards whose display is the one that the ELD of the sound output names (an AV receiver on
 * an HDMI output of its own). Where no output has that display, its ELD: the ELD of the sound card
 * carries the first byte of the allocation alone (the kernel's drm_edid_to_eld():
 * eld[DRM_ELD_SPEAKER] = data[0]), no height, and the descriptors of its formats (DeclaredBy()). The
 * HDA HDMI codec shows a display that declares none as having every speaker (0xffff): that is not
 * read. The bits as edid-decode (v4l-utils 1.32.0, parse-cta-block.cpp,
 * cta_speaker_map[]) and libdisplay-info 0.4.0 (cta.c, parse_speaker_alloc()) read them:
 * - byte 1: FL/FR, LFE1, FC, BL/BR (RL/RR before CTA-861-G), BC, FLc/FRc, RLC/RRC (deprecated),
 *   FLw/FRw;
 * - byte 2: TpFL/TpFR, TpC, TpFC, LS/RS, LFE2, TpBC, SiL/SiR, TpSiL/TpSiR;
 * - byte 3: TpBL/TpBR, BtFC, BtFL/BtFR, TpLS/TpRS (deprecated), LSd/RSd.
 * A receiver of CTA-861-D declares 5.1 as FL/FR, LFE, FC, RL/RR and 7.1 with RLC/RRC as well (the
 * channel allocation of HDMI's PCM carries 7.1 so): RL/RR are its surrounds then, RLC/RRC its backs.
 * Where LS/RS or SiL/SiR are declared, those are the surrounds and BL/BR the backs.
 * The two bits that CTA-861-H deprecates (F16, RLC/RRC; F33, TpLS/TpRS: "must be 0", libdisplay-info
 * 0.4.0 parse_speaker_alloc() reads neither in a block of revision 3) place no speaker of their own:
 * RLC/RRC are the backs only in the form of CTA-861-D, where nothing else names the backs (no LS/RS,
 * no SiL/SiR); where the surrounds are named, the backs are BL/BR's alone. TpLS/TpRS is never placed:
 * the top sides are TpSiL/TpSiR's. A block that sets it has it named with the speakers the plan has no
 * place for (DeclaredOffPlan()), so that nothing it says is lost.
 *
 * What declares them (DeclarerOf()): an EDID says which device it is of only through the physical
 * address of its HDMI vendor block (HDMI 1.4b 8.3.2, CEC's A.B.C.D, one level for each device on the
 * way down from the TV, which is 0.0.0.0). A source at depth 2 or more (x.y.0.0, y not 0) is
 * connected through a repeater, a sound bar, an AV receiver or a switch, and that device gives the
 * source an EDID of its own: the name and the picture of the display it passes on, its own sound
 * (the audio blocks are that device's). At depth 1 the source is on the display itself, and the
 * display's audio blocks are its own or those of a device on its eARC or ARC, which a TV forwards:
 * the EDID cannot tell which. An EDID without that address (DisplayPort, an ELD) says nothing of it.
 * None of these blocks says which speakers the device really has: a speaker allocation is what it
 * accepts; only a Room Configuration or Speaker Location Data Block (CTA-861-G) says the room.
 *
 * Kodi's channels name a 5.1 surround pair BL/BR or SL/SR as its decoder has them: on the plan both
 * are the surrounds (SL/SR), and BL/BR the backs only where the sides are there too.
 *
 * Pure: a host test runs it on real and made EDIDs (speakers_test.cpp).
 */
namespace KODI::UTILS::SPEAKER_PLAN
{

using Places = std::set<std::string>;

//! The Speaker Allocation Data Block of an EDID: its three bytes (a shorter one padded with 0)
struct Allocation
{
  std::array<uint8_t, 3> bytes{};
};

//! What an EDID declares of object-based sound, in its short audio descriptors
enum class Objects
{
  NOT_DECLARED,
  DECLARED,
  NOT_KNOWN, //!< the descriptor carries no bit for it that is verified here
};

//! The audio of an EDID that the plan needs
struct EdidAudio
{
  bool read = false; //!< a CTA-861 extension with data blocks was read
  std::optional<Allocation> allocation; //!< its speaker allocation, where it has one
  //! E-AC-3 with Joint Object Coding (Dolby Atmos over Dolby Digital Plus): the third byte of its
  //! descriptor, bit 0 ("Dolby Audio and Dolby Atmos over HDMI", as edid-decode reads it)
  bool eac3Joc = false;
  //! MAT (MLP): Dolby TrueHD with object audio PCM, bit 0 of the third byte (edid-decode); a MAT
  //! descriptor without it takes Dolby TrueHD alone
  bool matObjects = false;
  bool eac3 = false; //!< an E-AC-3 descriptor
  bool mat = false; //!< a MAT descriptor
  //! The speakers of its Room Configuration Data Block (extended tag 19), where it has one
  std::optional<Allocation> room;
  //! The named places of its Speaker Location Data Block (extended tag 20): CTA-861's speaker ids
  //! (0 FL ... 0x1b RS; libdisplay-info 0.4.0, enum di_cta_speaker_placement); a speaker given by
  //! coordinates only is not named and not placed
  std::vector<uint8_t> located;
  //! read from an ELD: its first byte of the allocation alone, no height
  bool fromEld = false;
  //! the physical address of its HDMI vendor block (A.B.C.D as 0xABCD; HDMI 1.4b 8.3.2), 0xFFFF where
  //! it has none
  uint16_t physicalAddress = 0xFFFF;
};

/*!
 * \brief The audio of an EDID: the first speaker allocation, and the descriptors of E-AC-3 and
 *        MAT, of its CTA-861 extensions (revision 3 and later, as the kernel reads them)
 */
inline EdidAudio AudioOfEdid(std::span<const uint8_t> edid)
{
  constexpr std::size_t BLOCK = 128;
  EdidAudio audio;
  for (std::size_t at = BLOCK; at + BLOCK <= edid.size(); at += BLOCK)
  {
    const std::span<const uint8_t> b = edid.subspan(at, BLOCK);
    if (b[0] != 0x02 || b[1] < 3 || b[2] < 4 || b[2] > BLOCK - 1)
      continue;
    audio.read = true;
    for (std::size_t i = 4; i < b[2];)
    {
      const unsigned int tag = b[i] >> 5;
      const std::size_t length = b[i] & 0x1F;
      if (i + 1 + length > b[2])
        break;
      if (tag == 4 && length >= 1 && !audio.allocation)
      {
        Allocation a;
        for (std::size_t k = 0; k < 3 && k < length; ++k)
          a.bytes[k] = b[i + 1 + k];
        audio.allocation = a;
      }
      // (extended tags, as libdisplay-info 0.4.0 reads them, cta.c: the Room Configuration Data
      // Block, 19, its flags and then three bytes of speakers; the Speaker Location Data Block,
      // 20, descriptors of two bytes, five with coordinates, the speaker id in the low five bits
      // of the second)
      else if (tag == 7 && length >= 1 && b[i + 1] == 19 && length >= 5 && !audio.room)
      {
        Allocation a;
        for (std::size_t k = 0; k < 3; ++k)
          a.bytes[k] = b[i + 3 + k];
        audio.room = a;
      }
      else if (tag == 7 && length >= 3 && b[i + 1] == 20)
      {
        std::size_t at = i + 2;
        const std::size_t end = i + 1 + length;
        while (at + 2 <= end)
        {
          const bool coordinates = (b[at] >> 6) & 1;
          if (coordinates && at + 5 > end)
            break;
          if (!coordinates)
            audio.located.push_back(static_cast<uint8_t>(b[at + 1] & 0x1F));
          at += coordinates ? 5 : 2;
        }
      }
      // (the HDMI vendor block, 00-0C-03 sent least significant byte first, and its physical address,
      // the first one only)
      else if (tag == 3 && length >= 5 && b[i + 1] == 0x03 && b[i + 2] == 0x0C && b[i + 3] == 0x00 &&
               audio.physicalAddress == 0xFFFF)
        audio.physicalAddress = static_cast<uint16_t>((b[i + 4] << 8) | b[i + 5]);
      else if (tag == 1)
      {
        for (std::size_t s = i + 1; s + 3 <= i + 1 + length; s += 3)
        {
          const unsigned int format = (b[s] >> 3) & 0xF;
          if (format == 10)
          {
            audio.eac3 = true;
            audio.eac3Joc |= (b[s + 2] & 0x01) != 0;
          }
          else if (format == 12)
          {
            audio.mat = true;
            audio.matObjects |= (b[s + 2] & 0x01) != 0;
          }
        }
      }
      i += 1 + length;
    }
  }
  return audio;
}

/*!
 * \brief The audio of an ELD (as ALSA gives it, the HDA ELD of the kernel: version 2 or 31 in the
 *        top five bits of byte 0, the length of the monitor name in byte 4, the count of short
 *        audio descriptors in the top four bits of byte 5, the speaker allocation in byte 7, the
 *        name from byte 20 and the descriptors after it): its first byte of the allocation alone
 */
inline EdidAudio AudioOfEld(std::span<const uint8_t> eld)
{
  EdidAudio audio;
  if (eld.size() < 20)
    return audio;
  const int version = (eld[0] & 0xF8) >> 3;
  if (version != 2 && version != 31)
    return audio;
  audio.read = true;
  audio.fromEld = true;
  Allocation a;
  a.bytes[0] = eld[7];
  audio.allocation = a;
  const std::size_t name = eld[4] & 0x1F;
  const std::size_t count = eld[5] >> 4;
  for (std::size_t s = 20 + name, n = 0; n < count && s + 3 <= eld.size(); ++n, s += 3)
  {
    const unsigned int format = (eld[s] >> 3) & 0xF;
    if (format == 10)
    {
      audio.eac3 = true;
      audio.eac3Joc |= (eld[s + 2] & 0x01) != 0;
    }
    else if (format == 12)
    {
      audio.mat = true;
      audio.matObjects |= (eld[s + 2] & 0x01) != 0;
    }
  }
  return audio;
}

inline bool Bit(const Allocation& a, int byte, int bit)
{
  return (a.bytes[byte] >> bit) & 1;
}

/*!
 * \brief The places of the plan that an allocation declares: FL FR FC FLOC FROC LFE SL SR BL BR BC
 *        TFL TFC TFR TC TSL TSR TBL TBC TBR (TSL/TSR: the top middle, TpSiL/TpSiR; the deprecated
 *        TpLS/TpRS too)
 */
inline Places Declared(const Allocation& a)
{
  Places p;
  const auto pair = [&p](const char* l, const char* r)
  {
    p.insert(l);
    p.insert(r);
  };
  if (Bit(a, 0, 0))
    pair("FL", "FR");
  if (Bit(a, 0, 1) || Bit(a, 1, 4))
    p.insert("LFE");
  if (Bit(a, 0, 2))
    p.insert("FC");
  if (Bit(a, 0, 4))
    p.insert("BC");
  if (Bit(a, 0, 5))
    pair("FLOC", "FROC");
  const bool rlrr = Bit(a, 0, 3);
  const bool rlcrrc = Bit(a, 0, 6);
  const bool sides = Bit(a, 1, 3) || Bit(a, 1, 6);
  if (sides)
  {
    // (CTA-861-G and later: the backs are BL/BR; RLC/RRC, deprecated, places nothing then)
    pair("SL", "SR");
    if (rlrr)
      pair("BL", "BR");
  }
  else
  {
    if (rlrr)
      pair("SL", "SR");
    if (rlcrrc)
      pair("BL", "BR");
  }
  if (Bit(a, 1, 0))
    pair("TFL", "TFR");
  if (Bit(a, 1, 1))
    p.insert("TC");
  if (Bit(a, 1, 2))
    p.insert("TFC");
  if (Bit(a, 1, 5))
    p.insert("TBC");
  // (TpLS/TpRS, byte 3 bit 3, deprecated by CTA-861-H: not placed, DeclaredOffPlan() names it)
  if (Bit(a, 1, 7))
    pair("TSL", "TSR");
  if (Bit(a, 2, 0))
    pair("TBL", "TBR");
  return p;
}

//! The speakers that an allocation declares and the plan has no place for (CTA-861's names)
inline std::vector<std::string> DeclaredOffPlan(const Allocation& a)
{
  std::vector<std::string> off;
  if (Bit(a, 0, 7))
    off.emplace_back("FLw/FRw");
  if (Bit(a, 1, 4))
    off.emplace_back("LFE2");
  if (Bit(a, 2, 1))
    off.emplace_back("BtFC");
  if (Bit(a, 2, 2))
    off.emplace_back("BtFL/BtFR");
  if (Bit(a, 2, 3))
    off.emplace_back("TpLS/TpRS (deprecated)");
  if (Bit(a, 2, 4))
    off.emplace_back("LSd/RSd");
  return off;
}

inline bool IsTop(const std::string& place)
{
  return place.size() > 1 && place[0] == 'T';
}

/*!
 * \brief The places of the plan that the speaker ids of a Speaker Location Data Block name (as
 *        Declared() has them: BL/BR are the backs where sides are named, else the surrounds); the
 *        ids the plan has no place for (FLw/FRw, the bottom ones) in off
 */
inline Places Located(const std::vector<uint8_t>& ids, std::vector<std::string>& off)
{
  Places p;
  bool sides = false;
  for (const uint8_t id : ids)
    sides |= id == 0x0a || id == 0x0b || id == 0x1a || id == 0x1b;
  for (const uint8_t id : ids)
  {
    switch (id)
    {
      case 0x00: p.insert("FL"); break;
      case 0x01: p.insert("FR"); break;
      case 0x02: p.insert("FC"); break;
      case 0x03: case 0x09: p.insert("LFE"); break;
      case 0x04: p.insert(sides ? "BL" : "SL"); break;
      case 0x05: p.insert(sides ? "BR" : "SR"); break;
      case 0x06: p.insert("FLOC"); break;
      case 0x07: p.insert("FROC"); break;
      case 0x08: p.insert("BC"); break;
      case 0x0a: case 0x1a: p.insert("SL"); break;
      case 0x0b: case 0x1b: p.insert("SR"); break;
      case 0x0c: p.insert("TFL"); break;
      case 0x0d: p.insert("TFR"); break;
      case 0x0e: p.insert("TFC"); break;
      case 0x0f: p.insert("TC"); break;
      case 0x10: p.insert("TBL"); break;
      case 0x11: p.insert("TBR"); break;
      case 0x12: p.insert("TSL"); break;
      case 0x13: p.insert("TSR"); break;
      case 0x14: p.insert("TBC"); break;
      case 0x15: off.emplace_back("BtFC"); break;
      case 0x16: off.emplace_back("BtFL"); break;
      case 0x17: off.emplace_back("BtFR"); break;
      case 0x18: off.emplace_back("FLw"); break;
      case 0x19: off.emplace_back("FRw"); break;
      default: break;
    }
  }
  return p;
}

/*!
 * \brief Every place that an EDID (or ELD) declares: its speaker allocation, its room configuration
 *        and its speaker locations together; off, the speakers it declares that the plan has no
 *        place for
 */
inline Places DeclaredPlaces(const EdidAudio& audio, std::vector<std::string>& off)
{
  off.clear();
  Places p;
  const auto add = [&p, &off](const Allocation& a)
  {
    for (const std::string& place : Declared(a))
      p.insert(place);
    for (const std::string& name : DeclaredOffPlan(a))
      if (std::find(off.begin(), off.end(), name) == off.end())
        off.push_back(name);
  };
  if (audio.allocation)
    add(*audio.allocation);
  if (audio.room)
    add(*audio.room);
  std::vector<std::string> locatedOff;
  for (const std::string& place : Located(audio.located, locatedOff))
    p.insert(place);
  for (const std::string& name : locatedOff)
    if (std::find(off.begin(), off.end(), name) == off.end())
      off.push_back(name);
  return p;
}

/*!
 * \brief The speakers that the device says it has in the room: its Room Configuration Data Block and
 *        the named places of its Speaker Location Data Block (not its speaker allocation, which is
 *        what it accepts); nothing where it has neither
 */
inline std::optional<Places> RoomPlaces(const EdidAudio& audio)
{
  if (!audio.room && audio.located.empty())
    return std::nullopt;
  Places p;
  if (audio.room)
    p = Declared(*audio.room);
  std::vector<std::string> off;
  for (const std::string& place : Located(audio.located, off))
    p.insert(place);
  return p;
}

//! Which device the speakers of an EDID are declared by, as far as its physical address tells
enum class Declarer
{
  //! the EDID gives no address (DisplayPort, an ELD, no HDMI vendor block): the device it names
  NAMED,
  //! depth 2 or more: a device between the source and the display (a sound bar, an AV receiver, a
  //! switch), whose own audio blocks these are, though the name is the display's
  REPEATER,
  //! depth 1: the display, or a device on its eARC or ARC that it forwards; the EDID cannot tell
  DISPLAY_OR_ITS_ARC,
};

//! The depth of a physical address: 1 for A.0.0.0, 2 for A.B.0.0...; 0 for 0.0.0.0 and for one with
//! a level of 0 before one that is not (not valid), or 0xFFFF (none)
inline int PhysicalDepth(uint16_t address)
{
  if (address == 0xFFFF)
    return 0;
  int depth = 0;
  bool ended = false;
  for (int n = 3; n >= 0; --n)
  {
    const int level = (address >> (4 * n)) & 0xF;
    if (level == 0)
      ended = true;
    else if (ended)
      return 0;
    else
      ++depth;
  }
  return depth;
}

inline Declarer DeclarerOf(const EdidAudio& audio)
{
  if (audio.fromEld)
    return Declarer::NAMED;
  const int depth = PhysicalDepth(audio.physicalAddress);
  return depth >= 2 ? Declarer::REPEATER : depth == 1 ? Declarer::DISPLAY_OR_ITS_ARC : Declarer::NAMED;
}

//! The address as CEC writes it, "2.2.0.0"; empty for none
inline std::string PhysicalAddressText(uint16_t address)
{
  if (address == 0xFFFF)
    return "";
  std::string s;
  for (int n = 3; n >= 0; --n)
    s += std::to_string((address >> (4 * n)) & 0xF) + (n ? "." : "");
  return s;
}

//! What is known of the sound output that the sink plays to, for DeclaredBy()
struct SinkFacts
{
  //! the audio engine said which output the sink plays to (the one it opened, or the one of the
  //! path in use: the passthrough output or the audio output)
  bool output = false;
  enum class Kind
  {
    DISPLAY, //!< an HDMI or DisplayPort output
    OTHER, //!< no graphics output carries it
    UNKNOWN,
  } kind = Kind::UNKNOWN;
  bool identity = false; //!< its ELD names its display, now or earlier in this run
  bool shown = false; //!< that display is the one Kodi shows on
  //! the EDID of that display, read from the output of the graphics card it is on (empty: no
  //! connected output has that display)
  std::vector<uint8_t> edid;
  std::vector<uint8_t> eld; //!< its ELD, where ALSA gave one
};

//! What the display or receiver declares, and from where
struct SinkDeclared
{
  std::optional<Places> places; //!< the places declared, where any are
  std::vector<std::string> off; //!< those declared that the plan has no place for
  //! why there are none: "none" (it declares none), "other" (the sound goes to no display),
  //! "otherdisplay" (to a display that no output has and whose ELD is not known), "notknown" (no
  //! output is known yet, or its display is not)
  std::string why;
  //! where they come from: "edid" (the EDID of the display Kodi shows on), "edidother" (of another
  //! output), "eld" (the ELD alone: no heights)
  std::string from;
  EdidAudio audio; //!< what was read, for the objects it declares
  //! which device declares them (DeclarerOf()), where any are
  Declarer declarer = Declarer::NAMED;
  //! the speakers it says it has in the room (RoomPlaces()): none where it says nothing of them
  std::optional<Places> room;
};

/*!
 * \brief What the display or receiver that the sound goes to declares: its EDID where an output of
 *        the graphics cards has its display, else its ELD, else why nothing is known. An EDID that
 *        declares no speaker is that (the ELD then carries 0 as well: the kernel copies the first
 *        byte of the block it does not have as 0).
 */
inline SinkDeclared DeclaredBy(const SinkFacts& facts)
{
  SinkDeclared d;
  if (!facts.output || facts.kind == SinkFacts::Kind::UNKNOWN)
  {
    d.why = "notknown";
    return d;
  }
  if (facts.kind == SinkFacts::Kind::OTHER)
  {
    d.why = "other";
    return d;
  }
  if (!facts.edid.empty())
  {
    d.audio = AudioOfEdid(facts.edid);
    if (d.audio.read)
      d.from = facts.shown ? "edid" : "edidother";
  }
  if (d.from.empty() && !facts.eld.empty())
  {
    d.audio = AudioOfEld(facts.eld);
    if (d.audio.read)
      d.from = "eld";
  }
  if (d.from.empty())
  {
    d.audio = EdidAudio{};
    d.why = facts.identity ? "otherdisplay" : "notknown";
    return d;
  }
  const Places places = DeclaredPlaces(d.audio, d.off);
  if (places.empty())
    d.why = "none";
  else
  {
    d.places = places;
    d.declarer = DeclarerOf(d.audio);
    d.room = RoomPlaces(d.audio);
  }
  return d;
}

/*!
 * \brief The layout of places as the number of floor speakers, of LFE and of heights ("5.1.2",
 *        "7.1"; "2.0"); empty for none
 */
inline std::string LayoutName(const Places& places)
{
  int floor = 0, lfe = 0, top = 0;
  for (const std::string& p : places)
  {
    if (p == "LFE")
      lfe = 1;
    else if (IsTop(p))
      ++top;
    else
      ++floor;
  }
  if (floor + lfe + top == 0)
    return "";
  std::string name = std::to_string(floor) + "." + std::to_string(lfe);
  if (top > 0)
    name += "." + std::to_string(top);
  return name;
}

/*!
 * \brief The places of Kodi's channel names (FL FR FC LFE BL BR FLOC FROC BC SL SR TFL TFR TFC TC
 *        TBL TBR TBC BLOC BROC) on the plan: a surround pair named BL/BR without SL/SR is the
 *        surrounds (SL/SR); BLOC/BROC, where they come with BL/BR, the backs
 */
inline Places Positions(const Places& names)
{
  Places p;
  const bool sides = names.count("SL") || names.count("SR");
  for (const std::string& n : names)
  {
    if ((n == "BL" || n == "BR") && !sides)
      p.insert(n == "BL" ? "SL" : "SR");
    else if (n == "BLOC" || n == "BROC")
      p.insert(n == "BLOC" ? "BL" : "BR");
    else
      p.insert(n);
  }
  return p;
}

//! Two names of a left and right pair (BL and BR, TFL and TFR, FLOC and FROC)
inline bool IsPair(const std::string& a, const std::string& b)
{
  if (a.size() != b.size())
    return false;
  int differ = 0;
  for (std::size_t i = 0; i < a.size(); ++i)
    if (a[i] != b[i])
    {
      if (!((a[i] == 'L' && b[i] == 'R') || (a[i] == 'R' && b[i] == 'L')))
        return false;
      ++differ;
    }
  return differ == 1;
}

//! Kodi's channel names that the plan places (Positions()); others (UNKNOWN1, ...) are not drawn
inline bool IsKnownChannel(const std::string& name)
{
  static const Places known{"FL",  "FR",  "FC",  "LFE", "BL",  "BR",  "FLOC", "FROC", "BC",  "SL",
                            "SR",  "TFL", "TFR", "TFC", "TC",  "TBL", "TBR",  "TBC",  "BLOC", "BROC"};
  return known.count(name) > 0;
}

//! Names from a list in any separator (";FL;FR;", "FL,FR", "FL, FR"), upper case
inline Places Names(const std::string& list)
{
  Places names;
  std::string token;
  const auto flush = [&]()
  {
    if (!token.empty())
      names.insert(token);
    token.clear();
  };
  for (const char c : list)
  {
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
      token += c;
    else if (c >= 'a' && c <= 'z')
      token += static_cast<char>(c - 'a' + 'A');
    else
      flush();
  }
  flush();
  return names;
}

//! ";A;B;" (a semicolon at each end, as the skin tests a name), empty for none
inline std::string Lit(const Places& places)
{
  if (places.empty())
    return "";
  std::string out = ";";
  for (const std::string& p : places)
    out += p + ";";
  return out;
}

//! Stream formats whose objects a receiver renders
enum class ObjectStream
{
  NONE,
  ATMOS_EAC3, //!< Dolby Digital Plus with Joint Object Coding
  ATMOS_TRUEHD, //!< Dolby TrueHD with Atmos
  DTSX, //!< DTS:X
};

//! The object format of a stream by its codec as VideoPlayer.AudioCodec has it
inline ObjectStream ObjectStreamOf(const std::string& codec)
{
  if (codec == "eac3_ddp_atmos")
    return ObjectStream::ATMOS_EAC3;
  if (codec == "truehd_atmos")
    return ObjectStream::ATMOS_TRUEHD;
  if (codec == "dtshd_ma_x" || codec == "dtshd_ma_x_imax")
    return ObjectStream::DTSX;
  return ObjectStream::NONE;
}

//! Whether the EDID declares that its sink renders the objects of that format
inline Objects ObjectsDeclared(const EdidAudio& audio, ObjectStream stream)
{
  switch (stream)
  {
    case ObjectStream::ATMOS_EAC3:
      return audio.eac3Joc ? Objects::DECLARED : Objects::NOT_DECLARED;
    case ObjectStream::ATMOS_TRUEHD:
      return audio.matObjects ? Objects::DECLARED : Objects::NOT_DECLARED;
    case ObjectStream::DTSX:
      // (bit 1 of the third byte of a DTS-HD descriptor, which edid-decode reads as DTS:X from
      // reverse engineering: not verified, so not taken)
      return Objects::NOT_KNOWN;
    default:
      return Objects::NOT_DECLARED;
  }
}

//! Where the sound goes, as the plan needs it
enum class Path
{
  NOT_KNOWN, //!< no sink open, or not known: what the stream has
  PASSTHROUGH, //!< the stream as it is, to the receiver
  DECODED, //!< PCM that Hades sends
};

//! What the plan says
struct Plan
{
  std::string sound; //!< the places that get sound (Lit())
  std::string objects; //!< the places the receiver renders objects to, beyond the bed
  std::string declared; //!< the places declared, which get nothing
  //! the receiver renders the objects: "yes" (to the places in objects, heights included),
  //! "noheights" (it declares Atmos and no speaker beyond the bed), "notdeclared" (it does not
  //! declare the stream's object format: it plays the bed), "notknown" (DTS:X, or its speakers
  //! not known); empty for a stream without objects, or one not passed through
  std::string objectsSaid;
};

/*!
 * \param stream the places of the stream's bed or channels (Positions())
 * \param sent the places of the channels that Hades sends, where it decodes (Positions())
 * \param declared the places that the display or receiver declares, where known
 */
inline Plan PlanOf(Path path,
                   const Places& stream,
                   const Places& sent,
                   const std::optional<Places>& declared,
                   ObjectStream objects,
                   Objects objectsDeclared)
{
  Plan plan;
  const Places& sound = path == Path::DECODED ? sent : stream;
  plan.sound = Lit(sound);
  const bool passedObjects = path == Path::PASSTHROUGH && objects != ObjectStream::NONE;
  const bool rendered = passedObjects && declared && objectsDeclared == Objects::DECLARED;
  Places obj, decl;
  if (declared)
    for (const std::string& p : *declared)
    {
      if (sound.count(p))
        continue;
      (rendered ? obj : decl).insert(p);
    }
  plan.objects = Lit(obj);
  plan.declared = Lit(decl);
  if (passedObjects)
    plan.objectsSaid = !declared || objectsDeclared == Objects::NOT_KNOWN ? "notknown"
                       : objectsDeclared != Objects::DECLARED             ? "notdeclared"
                       : obj.empty()                                      ? "noheights"
                                                                          : "yes";
  return plan;
}

/*!
 * \brief The matrix that swr_build_matrix2() is given: the whole block of 64 x 64 coefficients that
 *        libswresample writes, whatever the layouts
 *
 * libswresample (rematrix.c of FFmpeg 9.1) scales every coefficient of a block of SWR_CH_MAX x
 * SWR_CH_MAX (64, internal to it) when it normalises a matrix whose rows add up to more than maxval
 * and when it applies rematrix_volume: matrix[stride * out + in] for out and in up to 64, not up to
 * the channels of the layouts. A matrix of the input's channels times the output's (16 doubles for
 * 7.1 to stereo, with a stride of 8) was overrun by over 500 doubles: the heap of Kodi corrupted each
 * time the Audio page opened over a sound that the downmix folds, and Kodi crashed then or later
 * (in HarfBuzz shaping a label, in a std::map). Folded() reads it with this stride.
 */
inline constexpr std::size_t SWR_MATRIX_STRIDE = 64;
inline constexpr std::size_t SWR_MATRIX_SIZE = SWR_MATRIX_STRIDE * SWR_MATRIX_STRIDE;

/*!
 * \brief What a downmix folds into what: for each channel of the input that the output does not
 *        have, the output channels that it goes into, by a matrix as libswresample builds it
 *        (swr_build_matrix2(): matrix[out * stride + in], the weight of input in in output out)
 * \return "BL+BR > SL+SR; FC > FL+FR" in Kodi's channel names; dropped, the channels that go
 *         nowhere ("LFE")
 */
inline std::string Folded(const std::vector<std::string>& in,
                          const std::vector<std::string>& out,
                          const std::vector<double>& matrix,
                          std::size_t stride,
                          std::string& dropped)
{
  dropped.clear();
  struct Fold
  {
    std::vector<std::string> from;
    std::vector<std::string> to;
  };
  std::vector<Fold> folds;
  for (std::size_t i = 0; i < in.size(); ++i)
  {
    bool kept = false;
    for (const std::string& o : out)
      kept |= o == in[i];
    if (kept)
      continue;
    std::vector<std::string> to;
    for (std::size_t o = 0; o < out.size(); ++o)
      if (o * stride + i < matrix.size() && matrix[o * stride + i] != 0.0)
        to.push_back(out[o]);
    if (to.empty())
    {
      dropped += (dropped.empty() ? "" : ", ") + in[i];
      continue;
    }
    // (channels that go into the same outputs, together: BL+BR > SL+SR)
    bool joined = false;
    for (Fold& f : folds)
    {
      // a left and right pair that goes into a left and right pair, each into its side
      if (f.from.size() == 1 && f.to.size() == 1 && to.size() == 1 && IsPair(f.from[0], in[i]) &&
          IsPair(f.to[0], to[0]))
      {
        f.from.push_back(in[i]);
        f.to.push_back(to[0]);
        joined = true;
        break;
      }
      if (f.to == to)
      {
        f.from.push_back(in[i]);
        joined = true;
        break;
      }
    }
    if (!joined)
      folds.push_back({{in[i]}, to});
  }
  std::string text;
  for (const Fold& f : folds)
  {
    std::string from, to;
    for (const std::string& n : f.from)
      from += (from.empty() ? "" : "+") + n;
    for (const std::string& n : f.to)
      to += (to.empty() ? "" : "+") + n;
    text += (text.empty() ? "" : "; ") + from + " > " + to;
  }
  return text;
}

} // namespace KODI::UTILS::SPEAKER_PLAN
