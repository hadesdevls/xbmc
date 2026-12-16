/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: labels of Player.Process() named as in the CoreELEC builds that have them (avdvplus, and
// the cpm builds that it comes from: Player.Process(video.dovi.profile), video.dovi.el.type,
// video.source.hdr.type...), so that skins made for CoreELEC show their Dolby Vision and HDR badges.
// Only the names and the meaning of their values are theirs: an interface, no code of theirs. What
// each one says is worked out here from what Hades knows of the video that plays: the window system
// publishes it (CWinSystemGbmGLESContext::PublishDVInfo(): the properties hades.src.* and hades.dv.*
// of the Home window), and Value() turns it into the value of a label. What Hades does not know is
// not made up: such a label is empty.
//
// Hades never rewrites the Dolby Vision of a stream (no profile 7 made 8.1, no RPU taken out): the
// "source" labels of those builds (video.source.*), which there describe the file before such a
// conversion, say here the same as the others. How the video goes out is what the labels of Hades
// say (Player.Process(videodvoutput), videodvlayers, videooutputhdrtype). Dolby Vision that Hades
// makes of HDR10+ or HDR10 is not the stream's: these labels describe the stream (HDR10+, HDR10).
//
// Not given, and why: the ".raw" HDR types (video.hdr.type.raw and the like: the two lineages number
// them differently, cpm with Dolby Vision 2, HLG 3 and HDR10+ 4, avdvplus with HDR10+ 2, Dolby Vision
// 3, HLG 4 and HDR Vivid 5, so any number would be wrong for half of the skins);
// video.source.additional.hdr.type (the HDR10+ of a Dolby Vision stream is not known while it goes
// out natively); video.dovi.codec.string and video.dovi.dual.track (not published by the window
// system); and video.dovi.meta.version (its text is the builds' own). The audio labels of those
// builds that Hades gives (audio.bed.channels, audio.object.count, audio.dialnorm) are in
// PlayerGUIInfo.cpp, from cores/AudioEngine/Utils/AudioPresentation.h.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

namespace KODI::GUILIB::GUIINFO::COREELEC
{

//! The labels. Each is an info ID: PLAYER_PROCESS_COREELEC_FIRST + its value (GUIInfoLabels.h).
enum class Label : unsigned int
{
  HDR_TYPE, //!< video.hdr.type, video.source.hdr.type
  DOVI_HAS_CONFIG, //!< video.dovi.has.config
  DOVI_VERSION_MAJOR, //!< video.dovi.version.major
  DOVI_VERSION_MINOR, //!< video.dovi.version.minor
  DOVI_PROFILE, //!< video.dovi.profile, video.source.dovi.profile
  DOVI_LEVEL, //!< video.dovi.level
  DOVI_RPU_PRESENT, //!< video.dovi.rpu.present
  DOVI_EL_PRESENT, //!< video.dovi.el.present, video.source.dovi.el.present
  DOVI_BL_PRESENT, //!< video.dovi.bl.present
  DOVI_BL_COMPATIBILITY, //!< video.dovi.bl.signal.compatibility (and video.source.)
  DOVI_EL_TYPE, //!< video.dovi.el.type, video.source.dovi.el.type
  L1_MIN_PQ, //!< video.dovi.l1.min.pq
  L1_MAX_PQ, //!< video.dovi.l1.max.pq
  L1_AVG_PQ, //!< video.dovi.l1.avg.pq
  L1_MIN_NITS, //!< video.dovi.l1.min.nits
  L1_MAX_NITS, //!< video.dovi.l1.max.nits
  L1_AVG_NITS, //!< video.dovi.l1.avg.nits
  COUNT
};

struct Name
{
  std::string_view name;
  Label label;
};

//! The names, as the skins write them inside Player.Process()
inline constexpr std::array<Name, 22> NAMES = {{
    {"video.hdr.type", Label::HDR_TYPE},
    {"video.source.hdr.type", Label::HDR_TYPE},
    {"video.dovi.has.config", Label::DOVI_HAS_CONFIG},
    {"video.dovi.version.major", Label::DOVI_VERSION_MAJOR},
    {"video.dovi.version.minor", Label::DOVI_VERSION_MINOR},
    {"video.dovi.profile", Label::DOVI_PROFILE},
    {"video.source.dovi.profile", Label::DOVI_PROFILE},
    {"video.dovi.level", Label::DOVI_LEVEL},
    {"video.dovi.rpu.present", Label::DOVI_RPU_PRESENT},
    {"video.dovi.el.present", Label::DOVI_EL_PRESENT},
    {"video.source.dovi.el.present", Label::DOVI_EL_PRESENT},
    {"video.dovi.bl.present", Label::DOVI_BL_PRESENT},
    {"video.dovi.bl.signal.compatibility", Label::DOVI_BL_COMPATIBILITY},
    {"video.source.dovi.bl.signal.compatibility", Label::DOVI_BL_COMPATIBILITY},
    {"video.dovi.el.type", Label::DOVI_EL_TYPE},
    {"video.source.dovi.el.type", Label::DOVI_EL_TYPE},
    {"video.dovi.l1.min.pq", Label::L1_MIN_PQ},
    {"video.dovi.l1.max.pq", Label::L1_MAX_PQ},
    {"video.dovi.l1.avg.pq", Label::L1_AVG_PQ},
    {"video.dovi.l1.min.nits", Label::L1_MIN_NITS},
    {"video.dovi.l1.max.nits", Label::L1_MAX_NITS},
    {"video.dovi.l1.avg.nits", Label::L1_AVG_NITS},
}};

//! The label of a name (the parameter of Player.Process(), in any case); nothing for another name
inline std::optional<Label> FromName(std::string_view name)
{
  const auto same = [](std::string_view a, std::string_view b)
  {
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(),
                      [](char x, char y)
                      {
                        const auto lower = [](char c)
                        { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
                        return lower(x) == lower(y);
                      });
  };
  for (const Name& entry : NAMES)
    if (same(entry.name, name))
      return entry.label;
  return std::nullopt;
}

//! The Dolby Vision configuration record of the stream (AVDOVIDecoderConfigurationRecord: the
//! container's, or the one that Hades makes of its RPU where the container has none)
struct StreamDV
{
  int profile = 0;
  int level = 0;
  int compatibility = 0; //!< dv_bl_signal_compatibility_id
  int versionMajor = 0;
  int versionMinor = 0;
  bool rpu = false;
  bool el = false;
  bool bl = false;
};

//! The property hades.src.dv (the window system): "profile level compatibility major minor rpu el
//! bl", decimal numbers separated by single spaces
inline std::string FormatStreamDV(const StreamDV& dv)
{
  char text[64];
  std::snprintf(text, sizeof(text), "%d %d %d %d %d %d %d %d", dv.profile, dv.level,
                dv.compatibility, dv.versionMajor, dv.versionMinor, dv.rpu ? 1 : 0, dv.el ? 1 : 0,
                dv.bl ? 1 : 0);
  return text;
}

namespace DETAIL
{
//! numbers in 0...max, each after the one before and the separator, exactly as many as there are
//! places for them, and nothing else
template<std::size_t N>
inline bool ParseNumbers(std::string_view text,
                         std::string_view separator,
                         std::array<int, N>& out,
                         int max)
{
  std::size_t at = 0;
  for (std::size_t i = 0; i < N; ++i)
  {
    if (i > 0)
    {
      if (text.compare(at, separator.size(), separator) != 0)
        return false;
      at += separator.size();
    }
    if (at >= text.size() || text[at] < '0' || text[at] > '9')
      return false;
    long value = 0;
    while (at < text.size() && text[at] >= '0' && text[at] <= '9')
    {
      value = value * 10 + (text[at] - '0');
      if (value > max)
        return false;
      ++at;
    }
    out[i] = static_cast<int>(value);
  }
  return at == text.size();
}
} // namespace DETAIL

//! ... read: nothing for a text that is not one, or a record without a profile (no Dolby Vision)
inline std::optional<StreamDV> ParseStreamDV(std::string_view text)
{
  std::array<int, 8> n{};
  if (!DETAIL::ParseNumbers(text, " ", n, 255) || n[0] == 0 || n[5] > 1 || n[6] > 1 || n[7] > 1)
    return std::nullopt;
  return StreamDV{n[0], n[1], n[2], n[3], n[4], n[5] == 1, n[6] == 1, n[7] == 1};
}

//! What the stream is, as the demuxer says it
enum class StreamHdr
{
  NOT_KNOWN, //!< no video stream was opened yet
  NONE,
  HDR10,
  HDR10PLUS,
  DOLBYVISION,
  HLG
};

//! The property hades.src.hdrtype (the window system): what the video stream is. origin: 0 as the
//! demuxer says (its own), 1 Dolby Vision that Hades makes of its HDR10+ metadata, 2 Dolby Vision
//! that Hades measures from its HDR10 picture (CDVDStreamInfo::doviFromHdr10Plus, doviMeasured);
//! hdr10PlusNow: the frame drawn now passes on HDR10+ metadata of its own (the demuxer says HDR10 of
//! such a stream; CWinSystemGbm::HDR10PlusInVideo(), as the player information of Hades says it).
//! Empty while not known.
inline std::string StreamHdrName(StreamHdr hint, int origin, bool hdr10PlusNow)
{
  if (origin == 1)
    return "hdr10plus";
  if (origin == 2)
    return hdr10PlusNow ? "hdr10plus" : "hdr10";
  // (Hades: 3, an HLG stream sent as Dolby Vision, with its picture converted to PQ: it is HLG)
  if (origin == 3)
    return "hlg";
  switch (hint)
  {
    case StreamHdr::NONE:
      return "sdr";
    case StreamHdr::HDR10:
      return hdr10PlusNow ? "hdr10plus" : "hdr10";
    case StreamHdr::HDR10PLUS:
      return "hdr10plus";
    case StreamHdr::DOLBYVISION:
      return "dolbyvision";
    case StreamHdr::HLG:
      return "hlg";
    case StreamHdr::NOT_KNOWN:
    default:
      return "";
  }
}

//! What the labels are made of: the properties of the Home window that the window system publishes
struct Facts
{
  std::string hdrType; //!< hades.src.hdrtype (StreamHdrName()); empty while not known
  std::string dv; //!< hades.src.dv (FormatStreamDV()): of a stream with Dolby Vision of its own
  std::string layers; //!< hades.dv.layers: FEL, FELGAP, MEL, MELSKIP, BL, or empty
  std::string l1pq; //!< hades.dv.l1pq: "min / avg / max", L1 as 12-bit PQ codes, or empty
};

namespace DETAIL
{
//! the name of an HDR type in those builds; empty for a type that is not one of these
inline std::string HdrText(std::string_view type)
{
  if (type == "sdr")
    return "SDR";
  if (type == "hdr10")
    return "HDR10";
  if (type == "hdr10plus")
    return "HDR10+";
  if (type == "dolbyvision")
    return "Dolby Vision";
  if (type == "hlg")
    return "HLG HDR";
  return {};
}

//! SMPTE ST 2084: a 12-bit PQ code value in cd/m2
inline double PQToNits(int code)
{
  constexpr double m1 = 2610.0 / 16384.0;
  constexpr double m2 = 2523.0 / 4096.0 * 128.0;
  constexpr double c1 = 3424.0 / 4096.0;
  constexpr double c2 = 2413.0 / 4096.0 * 32.0;
  constexpr double c3 = 2392.0 / 4096.0 * 32.0;
  const double e = std::pow(std::clamp(code, 0, 4095) / 4095.0, 1.0 / m2);
  return 10000.0 * std::pow(std::max(e - c1, 0.0) / (c2 - c3 * e), 1.0 / m1);
}

inline std::string Decimals(double value, int decimals)
{
  char text[32];
  std::snprintf(text, sizeof(text), "%.*f", decimals, value);
  return text;
}

//! "min / avg / max", 12-bit PQ codes
inline std::optional<std::array<int, 3>> ParseL1(std::string_view text)
{
  std::array<int, 3> pq{};
  if (!ParseNumbers(text, " / ", pq, 4095))
    return std::nullopt;
  return pq;
}
} // namespace DETAIL

//! The value of a label, as those builds give it: numbers in decimal, flags "1" or "0", the type of
//! enhancement layer "full" (FEL), "minimum" (MEL) or "none"; for a stream without Dolby Vision of
//! its own, "0" and "none" (what they give then); empty where Hades does not know it.
inline std::string Value(Label label, const Facts& facts)
{
  const std::string hdr = DETAIL::HdrText(facts.hdrType);
  if (hdr.empty())
    return {};
  const bool dolbyVision = facts.hdrType == "dolbyvision";
  const std::optional<StreamDV> dv =
      dolbyVision ? ParseStreamDV(facts.dv) : std::optional<StreamDV>{};
  // a number of the record: "0" without Dolby Vision, empty where its record is not known
  const auto number = [&](int StreamDV::*field) -> std::string
  {
    if (!dolbyVision)
      return "0";
    return dv ? std::to_string((*dv).*field) : std::string();
  };
  const auto flag = [&](bool StreamDV::*field) -> std::string
  {
    if (!dolbyVision)
      return "0";
    return dv ? ((*dv).*field ? "1" : "0") : std::string();
  };
  // L1 of the RPU of the picture that went out last (only native output reads it)
  const auto l1 = [&](int index, bool nits) -> std::string
  {
    if (!dv)
      return {};
    const auto pq = DETAIL::ParseL1(facts.l1pq);
    if (!pq)
      return {};
    const int code = (*pq)[index];
    if (!nits)
      return std::to_string(code);
    // (the minimum to a tenth of a thousandth, as it is small; the others to the unit)
    return DETAIL::Decimals(DETAIL::PQToNits(code), index == 0 ? 4 : 0);
  };
  switch (label)
  {
    case Label::HDR_TYPE:
      return hdr;
    case Label::DOVI_HAS_CONFIG:
      return dv ? "1" : "0";
    case Label::DOVI_VERSION_MAJOR:
      return number(&StreamDV::versionMajor);
    case Label::DOVI_VERSION_MINOR:
      return number(&StreamDV::versionMinor);
    case Label::DOVI_PROFILE:
      return number(&StreamDV::profile);
    case Label::DOVI_LEVEL:
      return number(&StreamDV::level);
    case Label::DOVI_RPU_PRESENT:
      return flag(&StreamDV::rpu);
    case Label::DOVI_EL_PRESENT:
      return flag(&StreamDV::el);
    case Label::DOVI_BL_PRESENT:
      return flag(&StreamDV::bl);
    case Label::DOVI_BL_COMPATIBILITY:
      return number(&StreamDV::compatibility);
    case Label::DOVI_EL_TYPE:
      if (!dolbyVision)
        return "none";
      if (!dv)
        return {};
      if (!dv->el)
        return "none";
      // FEL or MEL is a matter of the RPU of each picture (its NLQ), and is known where the
      // enhancement layer is drawn: native output, or rebuilt as HDR10 (hades.dv.layers); FELGAP
      // is a FEL whose enhancement layer is missing now, MELSKIP a MEL whose layer is not decoded
      if (facts.layers == "FEL" || facts.layers == "FELGAP")
        return "full";
      if (facts.layers == "MEL" || facts.layers == "MELSKIP")
        return "minimum";
      return {};
    case Label::L1_MIN_PQ:
      return l1(0, false);
    case Label::L1_AVG_PQ:
      return l1(1, false);
    case Label::L1_MAX_PQ:
      return l1(2, false);
    case Label::L1_MIN_NITS:
      return l1(0, true);
    case Label::L1_AVG_NITS:
      return l1(1, true);
    case Label::L1_MAX_NITS:
      return l1(2, true);
    case Label::COUNT:
    default:
      return {};
  }
}

} // namespace KODI::GUILIB::GUIINFO::COREELEC
