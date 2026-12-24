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
#include <cmath>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/*!
 * \file
 * \brief Hades: picture profiles. A profile is a name, the videos it is for (their format, the peak of
 *        the display they were mastered on, the display they play on and the first picture) and the values some
 *        settings of the picture take for those videos, in place of their own. One profile at most applies
 *        to a video: the first of the list whose conditions the video meets. It is decided once, with the
 *        first picture of the video, and said in kodi.log and in the player information.
 *
 * Why: a setting such as the curve of the mapping or "Brighter than mastered" is one value for every
 * video, while a film mastered at 4000 cd/m2 and one mastered at 1000 may be wanted otherwise, on a TV
 * and on a projector too. There are no profiles by default: nothing measured says that another value is
 * better for another peak, so only the user makes them.
 *
 * A profile only sets settings that exist (Settings()), each to a value that the setting itself offers:
 * the caller checks that against the setting's own definition in Kodi. The profiles are kept as one line
 * of text in a hidden setting (Parse(), Serialize()); the text is read strictly, whole or not at all, and
 * nothing in it is run. Nothing of Kodi is here: a host test runs it.
 */
namespace KODI::SETTINGS::PROFILES
{

//! Use v1 unless a condition needs the first picture. Older readers reject the complete v2 list.
constexpr std::string_view VERSION = "v1";
constexpr std::string_view PICTURE_VERSION = "v2";
//! ... and v3 where one needs to know whether the video is shown in 3D
constexpr std::string_view STEREO_VERSION = "v3";
//! At most this many profiles, settings in a profile, bytes of a name and bytes of the text
constexpr size_t MAX_PROFILES = 16;
constexpr size_t MAX_SETTINGS = 50; // (every one of Settings(), once)
constexpr size_t MAX_NAME = 40;
constexpr size_t MAX_TEXT = 49152; // (3.0: 16384 before it; sixteen profiles with every setting are some 40000)
//! Decide(): no profile for the video, chosen for it by hand ("None" in the video settings of the
//! player)
constexpr int NO_PROFILE = -2;

/*!
 * \brief The settings that a profile can set, in the order the editor offers them: each is read after
 *        the first picture of a video, so that a profile reaches the whole video
 *
 * Content mapping v4.0, the studio's trims (sent, and applied where Hades maps the picture: to SDR and,
 * 2.0, to an HDR display), the black lifted and "Brighter than mastered" of Dolby Vision (2.0: also of
 * standard Dolby Vision, which the TV maps), with (2.0) where the curve that takes a scene up starts
 * and how much of its rise it gives; the curves of Low-Latency, of Dolby Vision as HDR10 (also
 * of HDR10 adapted to the display) and (2.0) of Dolby Vision as SDR; and the three trades of HDR10
 * adapted to the display, none of them the most faithful. (3.0) And what a picture is given besides being
 * drawn as it is, SDR ones too (VideoRenderers/PictureExtras.h): the edges of its colour cleaned, the bands
 * of 8-bit SDR smoothed, its sharpness (in %, which the video settings keep for each video; the setting is
 * only here), and how a 4:3 one fills the screen, more stretched at its sides among others. And how it is made
 * larger: the upscaler of each kind of video (VideoRenderers/UpscalerChoice.h), and from how much larger on Kodi's
 * own good scalers take it. What carries the picture is not of a profile (the transport of HDR, its depth, the menus
 * and SDR videos in Dolby Vision): it changes how a video goes out, not how it looks. (3.0) And the picture by hand
 * (windowing/gbm/PictureByHand.h): the shape of the curve, the times of the scenes, the peak of the film, a curve that the
 * user drew (by its number) and the colour. And the light that a video has more of while it is shown in 3D, for the
 * glasses. The list only grows, at its end: every profile that was kept is still read.
 */
inline const std::vector<std::string>& Settings()
{
  static const std::vector<std::string> settings{
      "videoscreen.hadesdvcm40",           "videoscreen.hadesdvnotrims",
      "videoscreen.hadesdvtrimpass",       "videoscreen.hadesdvtrimpasshdr",
      "videoscreen.hadesdvblacklift",      "videoscreen.hadesdvbrighter",
      "videoscreen.hadesdvexpand",         "videoscreen.hadesdvbrighterstart",
      "videoscreen.hadesdvbrighteramount", "videoscreen.hadesdvllcurve",
      "videoscreen.hadesdvhdr10curve",     "videoscreen.hadesdvsdrcurve",
      "videoscreen.hadeshdr10brightness",  "videoscreen.hadeshdr10highlights",
      "videoscreen.hadeshdr10specks",      "videoscreen.hadeschromaedges",
      "videoscreen.hadesdeband",           "videoscreen.hadessharpness",
      "videoplayer.stretch43",             "videoplayer.hadesupscalerhd",
      "videoplayer.hadesupscalersd",       "videoplayer.hadesupscalerfast",
      "videoplayer.hadesupscaleranime",    "videoplayer.hqscalers",
      "videoscreen.hadesmapstart",
      "videoscreen.hadesmapshoulder",
      "videoscreen.hadesmapmidtones",
      "videoscreen.hadesmapshadows",
      "videoscreen.hadesmapcolour",
      "videoscreen.hadesscenerise",
      "videoscreen.hadesscenefall",
      "videoscreen.hadesfilmpeak",
      "videoscreen.hadescurve",
      "videoscreen.hadessaturation",
      "videoscreen.hadeshue",
      "videoscreen.hadessatred",
      "videoscreen.hadessatyellow",
      "videoscreen.hadessatgreen",
      "videoscreen.hadessatcyan",
      "videoscreen.hadessatblue",
      "videoscreen.hadessatmagenta",
      "videoscreen.hadeshuered",
      "videoscreen.hadeshueyellow",
      "videoscreen.hadeshuegreen",
      "videoscreen.hadeshuecyan",
      "videoscreen.hadeshueblue",
      "videoscreen.hadeshuemagenta",
      "videoscreen.hadesraisedblack",
      "videoscreen.hadesburntsubs",
      "videoplayer.hades3dbrighter",
  };
  return settings;
}

inline bool IsProfileSetting(std::string_view id)
{
  for (const std::string& s : Settings())
    if (s == id)
      return true;
  return false;
}

//! The videos a profile is for, by their own format (not by how they go out)
enum class Format
{
  ANY_HDR, //!< any HDR video: Dolby Vision, HDR10, HDR10+ or HLG
  DV, //!< Dolby Vision, of any profile
  DV5, //!< Dolby Vision profile 5
  DV7, //!< Dolby Vision profile 7 (two layers)
  DV8, //!< Dolby Vision profile 8 (8.1 on HDR10, 8.4 on HLG)
  HDR10, //!< HDR10 without HDR10+ metadata
  HDR10PLUS, //!< HDR10+
  HLG, //!< HLG
  SDR, //!< not HDR
};

//! The formats in the order of the editor, with the key of the text
struct FormatKey
{
  Format format;
  const char* key;
  const char* english; //!< for kodi.log
};

inline const std::vector<FormatKey>& Formats()
{
  static const std::vector<FormatKey> formats{
      {Format::ANY_HDR, "any", "any HDR video"},
      {Format::DV, "dv", "Dolby Vision"},
      {Format::DV5, "dv5", "Dolby Vision profile 5"},
      {Format::DV7, "dv7", "Dolby Vision profile 7"},
      {Format::DV8, "dv8", "Dolby Vision profile 8"},
      {Format::HDR10, "hdr10", "HDR10"},
      {Format::HDR10PLUS, "hdr10plus", "HDR10+"},
      {Format::HLG, "hlg", "HLG"},
      {Format::SDR, "sdr", "SDR"},
  };
  return formats;
}

inline const FormatKey& KeyOf(Format format)
{
  for (const FormatKey& f : Formats())
    if (f.format == format)
      return f;
  return Formats().front();
}

//! What a video is, as a profile's format is matched against it
enum class Kind
{
  SDR, //!< not HDR
  DV5,
  DV7,
  DV8,
  DV_OTHER, //!< Dolby Vision of another profile, or of a profile not known
  HDR10,
  HDR10PLUS,
  HLG,
};

inline bool FormatMatches(Format format, Kind kind)
{
  switch (format)
  {
    case Format::ANY_HDR:
      return kind != Kind::SDR;
    case Format::DV:
      return kind == Kind::DV5 || kind == Kind::DV7 || kind == Kind::DV8 || kind == Kind::DV_OTHER;
    case Format::DV5:
      return kind == Kind::DV5;
    case Format::DV7:
      return kind == Kind::DV7;
    case Format::DV8:
      return kind == Kind::DV8;
    case Format::HDR10:
      return kind == Kind::HDR10;
    case Format::HDR10PLUS:
      return kind == Kind::HDR10PLUS;
    case Format::HLG:
      return kind == Kind::HLG;
    case Format::SDR:
      return kind == Kind::SDR;
  }
  return false;
}

//! The peak of mastering that a profile is for: any (also not known), or more than `above` and up to
//! `upTo` cd/m2 (0: no upper bound). Two profiles "up to N" and "more than N" never both hold.
struct PeakRange
{
  bool any = true;
  int above = 0;
  int upTo = 0;

  bool operator==(const PeakRange&) const = default;
};

constexpr int MAX_PEAK = 10000;

//! Whether a peak of mastering (cd/m2; 0 not known) is in a range: "more than" excludes its bound, "up to"
//! includes it
inline bool PeakMatches(const PeakRange& range, int peak)
{
  if (range.any)
    return true;
  if (peak <= 0)
    return false;
  return peak > range.above && (range.upTo == 0 || peak <= range.upTo);
}

namespace DETAIL
{
// SMPTE ST 2084
constexpr double M1 = 2610.0 / 16384.0;
constexpr double M2 = 2523.0 / 4096.0 * 128.0;
constexpr double C1 = 3424.0 / 4096.0;
constexpr double C2 = 2413.0 / 4096.0 * 32.0;
constexpr double C3 = 2392.0 / 4096.0 * 32.0;

inline double NitsOfPq(double pq)
{
  const double e = std::pow(std::clamp(pq, 0.0, 1.0), 1.0 / M2);
  return 10000.0 * std::pow(std::max(e - C1, 0.0) / (C2 - C3 * e), 1.0 / M1);
}

//! The 12-bit PQ level of a luminance, rounded, as the metadata of Dolby Vision carry it
inline int CodeOfNits(int nits)
{
  const double y = std::pow(nits / 10000.0, M1);
  return static_cast<int>(std::lround(std::pow((C1 + C2 * y) / (1.0 + C3 * y), M2) * 4095.0));
}
} // namespace DETAIL

/*!
 * \brief The peak of a mastering display given as a 12-bit PQ level (source_max_pq of Dolby Vision), in
 *        cd/m2: the roundest luminance whose level it is
 *
 * A level stands for a span of luminances (some 2 cd/m2 at 1000, 9 at 4000): 3079 is 1000.6 cd/m2 and 3696
 * is 3999.7, while they are the levels of displays of 1000 and 4000 cd/m2. Rounded alone, a film mastered at
 * 1000 would be "more than 1000". The peak is taken as the multiple of 1000, else of 500, 100, 50, 10, 5 or 1
 * cd/m2 that has this level; 0 for level 0.
 */
inline int PeakOfPq(unsigned int pq12)
{
  if (pq12 == 0)
    return 0;
  pq12 = std::min(pq12, 4095u);
  const double nits = DETAIL::NitsOfPq(pq12 / 4095.0);
  for (const int step : {1000, 500, 100, 50, 10, 5, 1})
  {
    const int low = static_cast<int>(nits / step) * step;
    for (const int n : {low, low + step})
      if (n > 0 && n <= MAX_PEAK && DETAIL::CodeOfNits(n) == static_cast<int>(pq12))
        return n;
  }
  return std::clamp(static_cast<int>(std::lround(nits)), 1, MAX_PEAK);
}

//! The display that a profile is for: any, or one by the maker and product of its EDID, and its
//! name (as KODI::UTILS::SameDisplay() compares them)
struct Display
{
  bool any = true;
  uint16_t maker = 0;
  uint16_t product = 0;
  std::string model;

  bool operator==(const Display&) const = default;
};

inline bool DisplayMatches(const Display& wanted, const Display& now)
{
  if (wanted.any)
    return true;
  if (now.any || wanted.maker == 0 || wanted.maker != now.maker || wanted.product != now.product)
    return false;
  return wanted.model.empty() || now.model.empty() || wanted.model == now.model;
}

//! One setting that a profile sets, and its value (a boolean as 1 or 0)
struct Set
{
  std::string setting;
  int value = 0;

  bool operator==(const Set&) const = default;
};

//! Decoded dimensions before scaling, initial renderer rate and scan of the video.
//! Zero or UNSPECIFIED means no condition in a rule and unknown in the first picture.
//! Only a rule without the corresponding condition matches an unknown value.
enum class Scan
{
  UNSPECIFIED,
  PROGRESSIVE,
  INTERLACED,
};

//! Whether the glasses are on: a video of two views that is shown as such, or anything else (a 2D video, a 3D one
//! shown in 2D). Unlike the rest of it, it can change while the video plays
enum class Views
{
  UNSPECIFIED,
  IN_2D,
  IN_3D,
};

constexpr int MAX_PIXELS = 65535;
constexpr std::array<int, 16> PLAYBACK_RATES{
    0, 23976, 24000, 25000, 29970, 30000, 47952, 48000,
    50000, 59940, 60000, 95904, 96000, 100000, 119880, 120000};

struct VideoSpec
{
  unsigned int width = 0;
  unsigned int height = 0;
  int milliFps = 0;
  Scan scan = Scan::UNSPECIFIED;
  Views views = Views::UNSPECIFIED;

  bool operator==(const VideoSpec&) const = default;

  bool Matches(const VideoSpec& video) const
  {
    return (!width || width == video.width) && (!height || height == video.height) &&
           (!milliFps || milliFps == video.milliFps) &&
           (scan == Scan::UNSPECIFIED || scan == video.scan) &&
           (views == Views::UNSPECIFIED || views == video.views);
  }
};

//! The rate is already the one Kodi configures, including its handling of fields. Never double
//! it again or infer a rate from a display mode. Keep a film reconstructed from fields at its
//! own cadence. Without a positive indication of either scan, leave it unknown.
inline VideoSpec FirstPicture(unsigned int width,
                              unsigned int height,
                              float configuredFps,
                              bool reconstructed,
                              bool interlaced,
                              bool progressive)
{
  const int rate = configuredFps >= 5.0f && configuredFps <= 120.0f
                       ? static_cast<int>(std::lround(static_cast<double>(configuredFps) * 1000.0))
                       : 0;
  const Scan scan = reconstructed ? Scan::PROGRESSIVE
                    : interlaced  ? Scan::INTERLACED
                    : progressive ? Scan::PROGRESSIVE
                                  : Scan::UNSPECIFIED;
  return {width, height, rate, scan, Views::UNSPECIFIED};
}

//! In fps, keeping 23.976 separate from 24 and 59.94 from 60.
inline std::string RateText(int milliFps)
{
  if (milliFps <= 0)
    return {};
  if (milliFps % 1000 == 0)
    return std::to_string(milliFps / 1000);
  std::string fraction = std::to_string(1000 + milliFps % 1000).substr(1);
  while (fraction.back() == '0')
    fraction.pop_back();
  return std::to_string(milliFps / 1000) + "." + fraction;
}

struct Profile
{
  std::string name;
  Format format = Format::ANY_HDR;
  PeakRange peak;
  Display display;
  std::vector<Set> sets;
  VideoSpec video;

  bool operator==(const Profile&) const = default;
};

//! Whether any of them is only for videos shown in 3D, or only for the others
inline bool ViewsMatter(const std::vector<Profile>& profiles)
{
  return std::any_of(profiles.begin(), profiles.end(),
                     [](const Profile& p) { return p.video.views != Views::UNSPECIFIED; });
}

namespace DETAIL
{
//! The bytes of a name or a display name kept as they are in the text; any other is %XX (upper case)
inline bool Plain(unsigned char c)
{
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' ||
         c == '.' || c == '_' || c == '-';
}

inline std::string Encode(std::string_view text)
{
  static const char hex[] = "0123456789ABCDEF";
  std::string out;
  for (const char ch : text)
  {
    const auto c = static_cast<unsigned char>(ch);
    if (Plain(c))
      out += ch;
    else
    {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}

inline int HexDigit(char c)
{
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

//! Well-formed UTF-8 (no overlong forms, no surrogates, at most U+10FFFF)
inline bool Utf8(std::string_view s)
{
  size_t i = 0;
  while (i < s.size())
  {
    const auto c = static_cast<unsigned char>(s[i]);
    size_t n = 0;
    uint32_t cp = 0;
    if (c < 0x80)
    {
      ++i;
      continue;
    }
    if (c >= 0xC2 && c <= 0xDF)
      n = 1, cp = c & 0x1F;
    else if (c >= 0xE0 && c <= 0xEF)
      n = 2, cp = c & 0x0F;
    else if (c >= 0xF0 && c <= 0xF4)
      n = 3, cp = c & 0x07;
    else
      return false;
    if (i + n >= s.size())
      return false;
    for (size_t k = 1; k <= n; ++k)
    {
      const auto cc = static_cast<unsigned char>(s[i + k]);
      if ((cc & 0xC0) != 0x80)
        return false;
      cp = (cp << 6) | (cc & 0x3F);
    }
    if ((n == 2 && cp < 0x800) || (n == 3 && (cp < 0x10000 || cp > 0x10FFFF)) ||
        (cp >= 0xD800 && cp <= 0xDFFF))
      return false;
    i += n + 1;
  }
  return true;
}

//! The text of a name: only the bytes that are not Plain() as %XX, the result well-formed UTF-8
//! without control characters; nothing where it is not so
inline std::optional<std::string> Decode(std::string_view text)
{
  std::string out;
  for (size_t i = 0; i < text.size(); ++i)
  {
    const char ch = text[i];
    if (ch == '%')
    {
      if (i + 2 >= text.size())
        return std::nullopt;
      const int hi = HexDigit(text[i + 1]);
      const int lo = HexDigit(text[i + 2]);
      if (hi < 0 || lo < 0)
        return std::nullopt;
      const auto c = static_cast<unsigned char>(hi * 16 + lo);
      // (one way only to write each name: a byte that may be written as itself is)
      if (Plain(c))
        return std::nullopt;
      out += static_cast<char>(c);
      i += 2;
    }
    else if (Plain(static_cast<unsigned char>(ch)))
      out += ch;
    else
      return std::nullopt;
  }
  for (const char ch : out)
  {
    const auto c = static_cast<unsigned char>(ch);
    if (c < 0x20 || c == 0x7F)
      return std::nullopt;
  }
  if (!Utf8(out))
    return std::nullopt;
  return out;
}

inline std::vector<std::string_view> Split(std::string_view text, char by)
{
  std::vector<std::string_view> parts;
  size_t start = 0;
  while (true)
  {
    const size_t at = text.find(by, start);
    if (at == std::string_view::npos)
    {
      parts.push_back(text.substr(start));
      return parts;
    }
    parts.push_back(text.substr(start, at - start));
    start = at + 1;
  }
}

//! A whole number in decimal without a sign or leading zeros (but "0"), up to `max`
inline std::optional<int> Number(std::string_view text, int max)
{
  if (text.empty() || text.size() > 9 || (text.size() > 1 && text[0] == '0'))
    return std::nullopt;
  int value = 0;
  for (const char c : text)
  {
    if (c < '0' || c > '9')
      return std::nullopt;
    value = value * 10 + (c - '0');
  }
  if (value > max)
    return std::nullopt;
  return value;
}

//! ... or a negative one ("-1"), for the value of a setting
inline std::optional<int> Integer(std::string_view text)
{
  if (!text.empty() && text[0] == '-')
  {
    const auto v = Number(text.substr(1), 999999999);
    if (!v || *v == 0)
      return std::nullopt;
    return -*v;
  }
  return Number(text, 999999999);
}

inline std::optional<uint16_t> Hex4(std::string_view text)
{
  if (text.size() != 4)
    return std::nullopt;
  unsigned value = 0;
  for (const char c : text)
  {
    const int d = HexDigit(c);
    if (d < 0)
      return std::nullopt;
    value = value * 16 + static_cast<unsigned>(d);
  }
  return static_cast<uint16_t>(value);
}

inline std::string Hex4Of(uint16_t value)
{
  static const char hex[] = "0123456789ABCDEF";
  std::string out(4, '0');
  for (int i = 3; i >= 0; --i, value >>= 4)
    out[static_cast<size_t>(i)] = hex[value & 15];
  return out;
}
} // namespace DETAIL

/*!
 * \brief Whether a profile may have this name: 1 to MAX_NAME bytes, none of them '[' or ']'
 *
 * Kodi reads those in a label as the marks of its formatting ([B], [COLOR ...], [CR]...): a name
 * with them changed how the editor, the player information and the questions show the text around
 * it. A text whose names have them is not read (Parse()), as any text not read whole.
 */
inline bool ValidName(std::string_view name)
{
  return !name.empty() && name.size() <= MAX_NAME && name.find_first_of("[]") == std::string_view::npos;
}

/*!
 * \brief The profiles of a text, read strictly: the whole text or nothing
 *
 * The text is "v1", then one field per profile, each after a ';':
 *   name ',' format ',' peak ',' display ',' setting '=' value ( '+' setting '=' value )*
 * In v2, each profile has one extra part just before its settings:
 *   width ':' height ':' milliFps ':' scan
 * Width and height are 1 to MAX_PIXELS decoded pixels. The rate is a positive value of
 * PLAYBACK_RATES, in thousandths of a frame per second. Scan is p or i. Each can be '*' (any).
 * In v3 that part has one value more, ":" views: 2d, 3d or '*'. The text is always of the first version that can say
 * what the profiles say.
 * - name: its bytes, those other than letters, digits, ' ', '.', '_' and '-' as %XX (upper case hex);
 *   1 to MAX_NAME bytes of UTF-8 without control characters, '[' or ']' (ValidName())
 * - format: a key of Formats()
 * - peak: '*' (any, also not known), or above '-' upTo in cd/m2, above from 0, upTo above it and up to
 *   MAX_PEAK, or empty (no upper bound; above then more than 0)
 * - display: '*' (any), or maker ':' product ':' name, the first two as four hex digits (upper case),
 *   the name as a profile's name (may be empty)
 * - setting: one of Settings(), once in a profile; value: a whole number (the caller checks it against
 *   the setting). 1 to MAX_SETTINGS of them.
 * An empty text is no profiles; so is "v1".
 * \param why where the text is not read, the first reason (for kodi.log)
 */
inline std::optional<std::vector<Profile>> Parse(std::string_view text, std::string* why = nullptr)
{
  using namespace DETAIL;
  const auto fail = [why](const std::string& reason) -> std::optional<std::vector<Profile>>
  {
    if (why)
      *why = reason;
    return std::nullopt;
  };
  std::vector<Profile> profiles;
  if (text.empty())
    return profiles;
  if (text.size() > MAX_TEXT)
    return fail("longer than " + std::to_string(MAX_TEXT) + " bytes");
  const std::vector<std::string_view> fields = Split(text, ';');
  const bool stereo = fields[0] == STEREO_VERSION;
  const bool picture = stereo || fields[0] == PICTURE_VERSION;
  if (!picture && fields[0] != VERSION)
    return fail("unknown version");
  if (fields.size() - 1 > MAX_PROFILES)
    return fail("more than " + std::to_string(MAX_PROFILES) + " profiles");
  for (size_t i = 1; i < fields.size(); ++i)
  {
    const std::string at = "profile " + std::to_string(i) + ": ";
    const std::vector<std::string_view> parts = Split(fields[i], ',');
    if (parts.size() != (picture ? 6u : 5u))
      return fail(at + (picture ? "not six parts" : "not five parts"));
    Profile p;
    const std::optional<std::string> name = Decode(parts[0]);
    if (!name || !ValidName(*name))
      return fail(at + (name && name->find_first_of("[]") != std::string::npos
                            ? "its name has [ or ], which Kodi reads as formatting"
                            : "its name"));
    p.name = *name;
    bool known = false;
    for (const FormatKey& f : Formats())
      if (parts[1] == f.key)
      {
        p.format = f.format;
        known = true;
      }
    if (!known)
      return fail(at + "its format");
    if (parts[2] != "*")
    {
      const std::vector<std::string_view> bounds = Split(parts[2], '-');
      if (bounds.size() != 2)
        return fail(at + "its peak");
      const std::optional<int> above = Number(bounds[0], MAX_PEAK - 1);
      const std::optional<int> upTo =
          bounds[1].empty() ? std::optional<int>(0) : Number(bounds[1], MAX_PEAK);
      if (!above || !upTo || (*upTo != 0 && *upTo <= *above) || (*upTo == 0 && *above == 0))
        return fail(at + "its peak");
      p.peak = {false, *above, *upTo};
    }
    if (parts[3] != "*")
    {
      const std::vector<std::string_view> d = Split(parts[3], ':');
      if (d.size() != 3)
        return fail(at + "its display");
      const std::optional<uint16_t> maker = Hex4(d[0]);
      const std::optional<uint16_t> product = Hex4(d[1]);
      const std::optional<std::string> model = Decode(d[2]);
      if (!maker || *maker == 0 || !product || !model || model->size() > MAX_NAME)
        return fail(at + "its display");
      p.display = {false, *maker, *product, *model};
    }
    if (picture)
    {
      const auto values = Split(parts[4], ':');
      if (values.size() != (stereo ? 5u : 4u))
        return fail(at + "its video conditions");
      const auto field = [](std::string_view item, int limit) -> std::optional<int>
      {
        if (item == "*")
          return 0;
        const auto n = Number(item, limit);
        return n && *n > 0 ? n : std::nullopt;
      };
      const auto width = field(values[0], MAX_PIXELS);
      const auto height = field(values[1], MAX_PIXELS);
      const auto rate = field(values[2], PLAYBACK_RATES.back());
      if (!width || !height || !rate ||
          !std::binary_search(PLAYBACK_RATES.begin(), PLAYBACK_RATES.end(), *rate))
        return fail(at + "its dimensions or playback rate");
      const auto scan = values[3];
      if (scan != "*" && scan != "p" && scan != "i")
        return fail(at + "its scan type");
      const auto views = stereo ? values[4] : std::string_view("*");
      if (views != "*" && views != "2d" && views != "3d")
        return fail(at + "whether it is shown in 3D");
      p.video = {static_cast<unsigned int>(*width), static_cast<unsigned int>(*height), *rate,
                 scan == "p" ? Scan::PROGRESSIVE
                 : scan == "i" ? Scan::INTERLACED
                               : Scan::UNSPECIFIED,
                 views == "2d"   ? Views::IN_2D
                 : views == "3d" ? Views::IN_3D
                                 : Views::UNSPECIFIED};
    }
    const std::vector<std::string_view> sets = Split(parts.back(), '+');
    if (sets.size() > MAX_SETTINGS)
      return fail(at + "more than " + std::to_string(MAX_SETTINGS) + " settings");
    for (const std::string_view s : sets)
    {
      const size_t eq = s.find('=');
      if (eq == std::string_view::npos)
        return fail(at + "a setting without its value");
      const std::string id(s.substr(0, eq));
      const std::optional<int> value = Integer(s.substr(eq + 1));
      if (!IsProfileSetting(id))
        return fail(at + "a setting that a profile cannot set");
      if (!value)
        return fail(at + "the value of " + id);
      for (const Set& other : p.sets)
        if (other.setting == id)
          return fail(at + id + " twice");
      p.sets.push_back({id, *value});
    }
    profiles.push_back(std::move(p));
  }
  if (stereo)
  {
    if (!ViewsMatter(profiles))
      return fail("v3 without a 3D condition");
  }
  else if (picture && std::none_of(profiles.begin(), profiles.end(),
                                   [](const Profile& p) { return p.video != VideoSpec{}; }))
    return fail("v2 without a video condition");
  return profiles;
}

//! The text of the profiles, as Parse() reads it back: the same profiles. Empty for none.
inline std::string Serialize(const std::vector<Profile>& profiles)
{
  using namespace DETAIL;
  if (profiles.empty())
    return {};
  const bool picture = std::any_of(profiles.begin(), profiles.end(),
                                   [](const Profile& p) { return p.video != VideoSpec{}; });
  const bool stereo = ViewsMatter(profiles);
  std::string text(stereo ? STEREO_VERSION : picture ? PICTURE_VERSION : VERSION);
  for (const Profile& p : profiles)
  {
    text += ';' + Encode(p.name) + ',' + KeyOf(p.format).key + ',';
    if (p.peak.any)
      text += '*';
    else
      text += std::to_string(p.peak.above) + '-' +
              (p.peak.upTo ? std::to_string(p.peak.upTo) : std::string());
    text += ',';
    if (p.display.any)
      text += '*';
    else
      text += Hex4Of(p.display.maker) + ':' + Hex4Of(p.display.product) + ':' + Encode(p.display.model);
    text += ',';
    if (picture)
    {
      const auto field = [](auto n) { return n ? std::to_string(n) : "*"; };
      text += field(p.video.width) + ':' + field(p.video.height) + ':' + field(p.video.milliFps) + ':';
      text += p.video.scan == Scan::PROGRESSIVE ? 'p'
              : p.video.scan == Scan::INTERLACED ? 'i'
                                                : '*';
      if (stereo)
        text += p.video.views == Views::IN_3D ? ":3d" : p.video.views == Views::IN_2D ? ":2d" : ":*";
      text += ',';
    }
    for (size_t i = 0; i < p.sets.size(); ++i)
      text += (i ? "+" : "") + p.sets[i].setting + '=' + std::to_string(p.sets[i].value);
  }
  return text;
}

//! What a video is, for the conditions of the profiles
struct Facts
{
  Kind kind = Kind::SDR;
  int dvProfile = 0; //!< of Dolby Vision, for kodi.log; 0 not known
  //! the peak of the display it was mastered on, in cd/m2 (rounded); 0 not known
  int peak = 0;
  //! where the peak comes from: "rpu" (the source display of its Dolby Vision metadata), "mdcv" (its
  //! mastering display metadata), or empty
  std::string peakFrom;
  //! the display it plays on (any: not known)
  Display display;
  VideoSpec video;
  bool twoViews = false; //!< a 3D video
  bool stereo = false; //!< 3D is shown: each eye is given a picture of its own

  //! Notes both, and what they come to for the conditions. \return whether that changed
  bool SetViews(bool ofTwoViews, bool in3D)
  {
    twoViews = ofTwoViews;
    stereo = in3D;
    return std::exchange(video.views, twoViews && stereo ? Views::IN_3D : Views::IN_2D) != video.views;
  }
};

//! A setting that the profile of a video sets, and the value it had
struct Applied
{
  std::string setting;
  int value = 0;
  int was = 0;
};

//! What the profiles decided for a video
struct Decision
{
  bool on = false; //!< the profiles are used (the switch)
  size_t count = 0; //!< the profiles there are
  int profile = -1; //!< the one that applies (its index), or -1
  std::string name; //!< its name
  bool forced = false; //!< chosen for the video by hand, not by its conditions
  bool byFolder = false; //!< a manual selection inherited from the containing folder
  bool checkedVideo = false; //!< a first-picture condition was evaluated
  VideoSpec matched; //!< the first-picture conditions of the winning automatic rule
  Format format = Format::ANY_HDR;
  PeakRange peak;
  bool display = false; //!< the rule required a particular display
  bool trial = false; //!< values of the picture only tried are over it (settings/HadesProfileTrial.h)
  std::vector<Applied> applied; //!< the settings it sets
  std::vector<std::string> notApplied; //!< those of its settings that it does not set, and why
};

/*!
 * \brief The profile of a video and what it sets
 * \param on the profiles are used
 * \param valid whether a value is one that a setting offers in this Kodi (its options, minimum,
 *        maximum and step; a boolean takes 0 and 1)
 * \param current the value of a setting now (a boolean as 1 or 0), or nothing where this Kodi has no
 *        such setting
 * \param forced a profile chosen for the video by hand (its index), NO_PROFILE (none chosen by hand),
 *        or -1: the first whose conditions the video meets
 */
inline Decision Decide(const Facts& facts,
                       const std::vector<Profile>& profiles,
                       bool on,
                       const std::function<bool(const std::string&, int)>& valid,
                       const std::function<std::optional<int>(const std::string&)>& current,
                       int forced = -1)
{
  Decision d;
  d.on = on;
  d.count = profiles.size();
  if (!on)
    return d;
  // (no profile, chosen by hand: every setting its own)
  if (forced == NO_PROFILE)
  {
    d.forced = true;
    return d;
  }
  if (forced >= 0 && static_cast<size_t>(forced) < profiles.size())
  {
    d.profile = forced;
    d.forced = true;
  }
  else
  {
    for (size_t i = 0; i < profiles.size() && d.profile < 0; ++i)
    {
      const Profile& p = profiles[i];
      if (FormatMatches(p.format, facts.kind) && PeakMatches(p.peak, facts.peak) &&
          DisplayMatches(p.display, facts.display))
      {
        if (p.video != VideoSpec{})
          d.checkedVideo = true;
        if (p.video.Matches(facts.video))
        {
          d.profile = static_cast<int>(i);
          d.matched = p.video;
          d.format = p.format;
          d.peak = p.peak;
          d.display = !p.display.any;
        }
      }
    }
  }
  if (d.profile < 0)
    return d;
  const Profile& p = profiles[static_cast<size_t>(d.profile)];
  d.name = p.name;
  for (const Set& s : p.sets)
  {
    const std::optional<int> now = current ? current(s.setting) : std::nullopt;
    if (!now)
      d.notApplied.push_back(s.setting + " (not in this build)");
    else if (!valid || !valid(s.setting, s.value))
      d.notApplied.push_back(s.setting + "=" + std::to_string(s.value) +
                             " (not a value that this setting offers)");
    else
      d.applied.push_back({s.setting, s.value, *now});
  }
  return d;
}

//! The short explanation in player information. Describe the winning conditions, never a
//! condition the profile did not require or the name of the display it was made for.
//! A manual choice bypasses the rules, including a request to use no profile.
template<typename Word>
inline std::string ProfileReason(const Decision& d, const Word& word)
{
  if (d.trial)
    return word(66350, "Being tried from Hades in your browser");
  if (!d.on || (!d.count && !d.forced))
    return {};

  const std::string mode = d.byFolder ? word(60803, "Picture profile (this folder)")
                           : d.forced ? word(413, "Manual")
                                      : word(52116, "Automatic");
  if (d.profile < 0)
    return mode + " · " + word(60802, "None (each setting as it is)");

  std::string text = std::to_string(d.profile + 1) + "/" + std::to_string(d.count) + " · " + mode;
  if (d.forced)
    return text;

  switch (d.format)
  {
    case Format::ANY_HDR: text += " · HDR"; break;
    case Format::DV: text += " · DV"; break;
    case Format::DV5: text += " · DV P5"; break;
    case Format::DV7: text += " · DV P7"; break;
    case Format::DV8: text += " · DV P8"; break;
    case Format::HDR10: text += " · HDR10"; break;
    case Format::HDR10PLUS: text += " · HDR10+"; break;
    case Format::HLG: text += " · HLG"; break;
    case Format::SDR: text += " · SDR"; break;
  }
  const VideoSpec& v = d.matched;
  if (v.width || v.height)
    text += " · " + (v.width ? std::to_string(v.width) : "*") + "×" +
            (v.height ? std::to_string(v.height) : "*");
  if (v.scan != Scan::UNSPECIFIED)
  {
    if (!v.height)
      text += " · ";
    text += v.scan == Scan::PROGRESSIVE ? "p" : "i";
  }
  if (v.milliFps)
    text += " · " + RateText(v.milliFps) + " fps";
  if (v.views != Views::UNSPECIFIED)
    text += v.views == Views::IN_3D ? " · 3D" : " · 2D";
  if (!d.peak.any)
  {
    std::string bounds;
    if (d.peak.above)
      bounds = ">" + std::to_string(d.peak.above);
    if (d.peak.upTo)
      bounds += std::string(bounds.empty() ? "≤" : ", ≤") + std::to_string(d.peak.upTo);
    std::string peak = word(52579, "Mastering peak: {0}");
    const auto slot = peak.find("{0}");
    if (slot != std::string::npos)
      text += " · " + peak.replace(slot, 3, bounds + " cd/m²");
  }
  if (d.display)
    text += " · " + word(51667, "Display");
  return text;
}

//! The value that the profile of a video gives a setting, or nothing
inline std::optional<int> ValueFor(const Decision& d, std::string_view setting)
{
  for (const Applied& a : d.applied)
    if (a.setting == setting)
      return a.value;
  return std::nullopt;
}

//! What a video is, in the words of kodi.log
inline std::string FactsText(const Facts& f)
{
  std::string kind;
  switch (f.kind)
  {
    case Kind::SDR:
      kind = "SDR";
      break;
    case Kind::DV5:
    case Kind::DV7:
    case Kind::DV8:
      kind = "Dolby Vision profile " + std::to_string(f.dvProfile ? f.dvProfile
                                                      : f.kind == Kind::DV5 ? 5
                                                      : f.kind == Kind::DV7 ? 7
                                                                            : 8);
      break;
    case Kind::DV_OTHER:
      kind = f.dvProfile ? "Dolby Vision profile " + std::to_string(f.dvProfile) : "Dolby Vision";
      break;
    case Kind::HDR10:
      kind = "HDR10";
      break;
    case Kind::HDR10PLUS:
      kind = "HDR10+";
      break;
    case Kind::HLG:
      kind = "HLG";
      break;
  }
  std::string text = kind + " video, ";
  if (f.peak > 0)
    text += "mastered at " + std::to_string(f.peak) + " cd/m2 (" +
            (f.peakFrom == "rpu" ? "the source display of its Dolby Vision metadata"
                                 : "its mastering display metadata") +
            ")";
  else
    text += "peak of mastering not known";
  text += ", on ";
  if (f.display.any)
    text += "a display not known";
  else
    text += "display " + DETAIL::Hex4Of(f.display.maker) + ":" + DETAIL::Hex4Of(f.display.product) +
            (f.display.model.empty() ? std::string() : " \"" + f.display.model + "\"");
  return text;
}

//! The first picture in the log. A missing value is unknown in the picture, any in a rule.
inline std::string VideoText(const VideoSpec& video, const std::string& missing)
{
  return (video.width ? std::to_string(video.width) : missing) + "x" +
         (video.height ? std::to_string(video.height) : missing) + ", " +
         (video.milliFps ? RateText(video.milliFps) : missing) + " fps, " +
         (video.scan == Scan::PROGRESSIVE ? "progressive"
          : video.scan == Scan::INTERLACED ? "interlaced"
                                           : missing) +
         (video.views == Views::IN_3D   ? ", shown in 3D"
          : video.views == Views::IN_2D ? ", shown in 2D"
                                        : "");
}

/*!
 * \brief The line of kodi.log of a video: what it is, the profile that applies (or that none does, and
 *        why), and each setting it sets with the value it had
 */
inline std::string LogLine(const Facts& facts, const Decision& d)
{
  std::string line = "Picture profiles: ";
  if (!d.on)
    return line + "off (Settings > System > Dolby Vision, expert level), " + std::to_string(d.count) +
           (d.count == 1 ? " profile" : " profiles") + " kept";
  line += "for this " + FactsText(facts) + ", ";
  if (d.byFolder)
    line += "folder selection, ";
  if (d.checkedVideo)
    line += "first picture " + VideoText(facts.video, "unknown") + ", ";
  if (d.profile < 0 && d.forced)
    return line + "no profile, as chosen for it by hand (" + std::to_string(d.count) +
           (d.count == 1 ? " profile)" : " profiles)") + "; every setting is its own";
  if (d.profile < 0)
    return line + "no profile applies (" + std::to_string(d.count) +
           (d.count == 1 ? " profile)" : " profiles)") + "; every setting is its own";
  line += "profile " + std::to_string(d.profile + 1) + " \"" + d.name + "\" " +
          (d.forced ? "chosen for it" : "applies");
  if (d.checkedVideo)
    line += " (first match, " + VideoText(d.matched, "any") + ")";
  if (d.applied.empty())
    line += ", and sets nothing";
  else
  {
    line += ", in place of the settings:";
    for (size_t i = 0; i < d.applied.size(); ++i)
      line += (i ? "; " : " ") + d.applied[i].setting + "=" + std::to_string(d.applied[i].value) +
              " (was " + std::to_string(d.applied[i].was) + ")";
  }
  if (!d.notApplied.empty())
  {
    line += "; not set:";
    for (size_t i = 0; i < d.notApplied.size(); ++i)
      line += (i ? "; " : " ") + d.notApplied[i];
  }
  return line;
}

//! Use the exact containing folder, including its source and final separator. A library
//! item can name a real file. An add-on or redirect resolving to a file cannot establish
//! that the other files served from the same location belong to the same collection.
inline std::string PictureFolder(std::string_view item,
                                 std::string_view played,
                                 std::string_view original)
{
  if (played.empty() || played.back() == '/' ||
      (item != played && !item.starts_with("videodb://")) ||
      (!original.empty() && original != played && !original.starts_with("videodb://")) ||
      played.find_first_of("\\?#|\r\n") != std::string_view::npos ||
      played.find('\0') != std::string_view::npos)
    return {};

  // Only plain local files and explicit SMB or NFS paths. Keep the server, port,
  // share and case intact. Never infer a folder from a host or from a session URL.
  size_t root = 0;
  if (played.starts_with("smb://") || played.starts_with("nfs://"))
  {
    root = played.find('/', 6);
    if (root == std::string_view::npos || root == 6 ||
        played.substr(6, root - 6).find_first_of("@% ") != std::string_view::npos)
      return {};
    // Encoded separators or dot segments can change which component is the file.
    for (size_t pos = played.find('%'); pos != std::string_view::npos;
         pos = played.find('%', pos + 1))
    {
      const auto code = played.substr(pos + 1, 2);
      if (code == "2f" || code == "2F" || code == "5c" || code == "5C" || code == "2e" ||
          code == "2E" || code == "25" || code == "00")
        return {};
    }
  }
  else if (played.front() != '/')
    return {};

  const size_t slash = played.rfind('/');
  const auto path = played.substr(root);
  if (slash == root || path.find("//") != std::string_view::npos ||
      path.find("/./") != std::string_view::npos || path.find("/../") != std::string_view::npos ||
      path.ends_with("/.") || path.ends_with("/.."))
    return {};
  return std::string(played.substr(0, slash + 1));
}

enum class Scope
{
  VIDEO,
  FOLDER
};

//! The profile chosen by hand for a film: none, or the one of this name
struct Chosen
{
  bool none = false; //!< no profile
  std::string name; //!< else the profile of this name
  std::string variant{}; //!< only when different profiles share this name

  bool operator==(const Chosen& other) const
  {
    return none == other.none && name == other.name && variant == other.variant;
  }
};

/*!
 * \brief The profile chosen by hand for a video in the video settings of the player ("Picture profile
 *        (this video)"), or nothing where it is to be chosen by the conditions of the profiles; and why
 *        not, where the profile chosen is no longer there
 * A profile is kept by its name, not its place: moved in the list, it is still the one chosen; renamed
 * or removed, the video is decided by the conditions again. A name alone keeps its original first
 * match. For an explicit choice between namesakes, require the same profile even after reordering.
 */
inline int ForcedOf(const std::optional<Chosen>& chosen,
                    const std::vector<Profile>& profiles,
                    std::string* why = nullptr,
                    std::string (*variantOf)(const Profile&) = nullptr)
{
  if (!chosen)
    return -1;
  if (chosen->none)
    return NO_PROFILE;
  for (size_t i = 0; i < profiles.size(); ++i)
    if (profiles[i].name == chosen->name &&
        (chosen->variant.empty() || (variantOf && variantOf(profiles[i]) == chosen->variant)))
      return static_cast<int>(i);
  if (why)
    *why = "the profile chosen for it by hand, \"" + chosen->name +
           "\", is no longer there";
  return -1;
}

//! Build the list and its selection together. Repeated copies of one rule have one menu entry.
inline std::vector<Chosen> ManualChoices(const std::vector<Profile>& profiles,
                                         const std::optional<Chosen>& chosen,
                                         std::string (*variantOf)(const Profile&),
                                         int& current,
                                         const std::optional<Chosen>& folder = {},
                                         int* folderRow = nullptr)
{
  const int forced = ForcedOf(chosen, profiles, nullptr, variantOf);
  current = forced == NO_PROFILE ? NO_PROFILE : -1;
  const int inherited = ForcedOf(folder, profiles, nullptr, variantOf);
  if (folderRow)
    *folderRow = inherited == NO_PROFILE ? NO_PROFILE : -1;
  std::vector<Chosen> choices;
  choices.reserve(profiles.size());
  for (size_t i = 0; i < profiles.size(); ++i)
  {
    const Profile& p = profiles[i];
    Chosen option{false, p.name};
    if (std::count_if(profiles.begin(), profiles.end(),
                      [&p](const Profile& other) { return p.name == other.name; }) > 1)
    {
      option.variant = variantOf(p);
      if (std::find(choices.begin(), choices.end(), option) != choices.end())
        continue;
    }
    if (forced == static_cast<int>(i))
      current = static_cast<int>(choices.size());
    if (folderRow && inherited == static_cast<int>(i))
      *folderRow = static_cast<int>(choices.size());
    choices.push_back(std::move(option));
  }
  return choices;
}

/*!
 * \brief The profiles chosen by hand for films, kept from one playback of a film to the next, as the
 *        output chosen for it (DVOutputMemory.h)
 * A film is named by a key, the SHA-256 of its path (or of what it is, for a film that keeps its
 * settings by what it is) in hexadecimal: the paths, which name films, are written nowhere. One line
 * per film, the most recent first: "<key> -" for no profile, "<key> =<name>" for the profile of that
 * name, or "<key> @<variant>=<name>" to distinguish namesakes. The variant is the 64 lowercase hex
 * digits of the digest of the serialized profile. Names use DETAIL::Encode(). What is not such a
 * line, and a key that comes again, is left out; past LIMIT films the oldest are forgotten.
 */
class CChosenMemory
{
public:
  static constexpr size_t LIMIT = 1000;

  static bool ValidKey(std::string_view key)
  {
    if (key.size() != 64)
      return false;
    for (const char c : key)
    {
      if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
        return false;
    }
    return true;
  }

  //! What a text says (what was kept before is replaced)
  void Parse(std::string_view text)
  {
    m_entries.clear();
    for (const std::string_view line : DETAIL::Split(text, '\n'))
    {
      if (m_entries.size() >= LIMIT)
        break;
      if (line.size() < 66 || line[64] != ' ')
        continue;
      const std::string_view key = line.substr(0, 64);
      std::string_view what = line.substr(65);
      if (!ValidKey(key) || Find(key))
        continue;
      Chosen chosen;
      if (what.size() > 66 && what.front() == '@' && what[65] == '=')
      {
        const auto variant = what.substr(1, 64);
        if (!ValidKey(variant))
          continue;
        chosen.variant = variant;
        what.remove_prefix(65);
      }
      if (what == "-")
        chosen.none = true;
      else if (what.size() > 1 && what[0] == '=')
      {
        const std::optional<std::string> name = DETAIL::Decode(what.substr(1));
        if (!name || !ValidName(*name))
          continue;
        chosen.name = *name;
      }
      else
        continue;
      m_entries.emplace_back(std::string(key), std::move(chosen));
    }
  }

  //! The text that says what is kept
  std::string Text() const
  {
    std::string text;
    for (const auto& [key, chosen] : m_entries)
    {
      text += key + " ";
      if (!chosen.variant.empty())
        text += "@" + chosen.variant;
      text += chosen.none ? "-\n" : "=" + DETAIL::Encode(chosen.name) + "\n";
    }
    return text;
  }

  //! What is kept for a film, if anything
  std::optional<Chosen> Find(std::string_view key) const
  {
    for (const auto& [kept, chosen] : m_entries)
    {
      if (kept == key)
        return chosen;
    }
    return std::nullopt;
  }

  /*!
   * \brief Keeps what is chosen for a film, as the most recent; nothing (automatic) forgets the film
   * \return whether what is kept changed (the text is to be written again)
   */
  bool Keep(std::string_view key, const std::optional<Chosen>& chosen)
  {
    if (!ValidKey(key) || (chosen && !chosen->none && !ValidName(chosen->name)) ||
        (chosen && !chosen->variant.empty() && (chosen->none || !ValidKey(chosen->variant))))
      return false;
    if (chosen && !m_entries.empty() && m_entries.front().first == key &&
        m_entries.front().second == *chosen)
      return false;
    bool changed = false;
    for (auto it = m_entries.begin(); it != m_entries.end(); ++it)
    {
      if (it->first == key)
      {
        m_entries.erase(it);
        changed = true;
        break;
      }
    }
    if (!chosen)
      return changed;
    m_entries.insert(m_entries.begin(), {std::string(key), *chosen});
    if (m_entries.size() > LIMIT)
      m_entries.resize(LIMIT);
    return true;
  }

  size_t Size() const { return m_entries.size(); }

private:
  std::vector<std::pair<std::string, Chosen>> m_entries;
};

} // namespace KODI::SETTINGS::PROFILES
