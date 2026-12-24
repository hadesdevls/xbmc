/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <vector>

/*!
 * \brief Hades: "Try 48 Hz on this display" (videoscreen.hadestry48hz, expert, off by default)
 *
 * A video of 47.952 or 48 fps on a display whose EDID announces no 48 Hz mode plays in Kodi's
 * choice: 60 Hz, or 120 Hz with 3:2 pulldown, each picture shown a different number of times. Many
 * displays that take the 24 Hz mode of CTA-861 take its 48 Hz mode too, which is the same timing
 * (the same totals, porches and syncs) at twice the pixel clock: VIC 93 (3840x2160 at 24 Hz,
 * 297 MHz, 5500 x 2250) gives VIC 114 (594 MHz), VIC 32 (1920x1080 at 24 Hz, 74.25 MHz,
 * 2750 x 1125) gives VIC 111 (148.5 MHz). 47.952 Hz is that mode at its clock divided by 1.001, as
 * Linux makes the 1/1.001 variant of a mode of CTA-861 (cea_mode_alternate_clock()).
 *
 * That mode needs the clock of 2160p at 60 Hz, 594 MHz, for 48 pictures: its lines are longer
 * (5500 pixels with the blanking, where 60 Hz has 4400). Over HDMI 2.0 (600 MHz) it leaves no room
 * for 10 bits in RGB, and a display that takes 60 Hz may not take it. The other shape (Shape) is the
 * display's own 60 Hz mode, the same timing at four fifths of its clock: 475.2 MHz at 2160p, which
 * is 594 MHz with 10 bits, and 118.8 MHz at 1080p. It is no mode of CTA-861, but a display that
 * locks to the clock and the totals it is given shows it; it is tried first, only inside what the
 * EDID says (Limits), and the 48 Hz mode of CTA-861 after it. A display that kept one gets that one.
 *
 * With the setting on, such a video gets that mode, made when Kodi chooses the mode for it out of
 * the display's own mode. It is put in no list, of the connector or of Kodi: no other choice,
 * menu or list meets it. The first time on a display (an EDID), at a size and for SDR or for HDR,
 * Kodi asks whether the picture is right, and goes back to its own choice by itself after 15
 * seconds without an answer; the answer is kept for that display. A refusal, or no answer, is not
 * asked again there until the setting is turned off (which forgets every answer) and on again; the
 * other shape, where the display has not been asked about it, is asked with the next video.
 *
 * Only what is decided is here, with nothing of Kodi in it, so that it can be tested by itself:
 * - Doubled(): the 48 Hz (or 47.952 Hz) timing made of a 24 Hz one, only where it is a 48 Hz
 *   timing of CTA-861; FourFifths(): the one made of a 60 Hz one; Made(): the one of the two that a
 *   mode makes;
 * - LimitsOf(), WithinLimits(): what the EDID says that keeps the display from the second;
 * - Decide(): whether a video gets one, which, is asked about it, or not;
 * - CAnswers: the answers of the displays, kept as text;
 * - CDoubledModes: the resolutions made, each at a place of its own after every place of the list.
 */
namespace KODI::WINDOWING::MODE48
{

// (the values of DRM_MODE_FLAG_* of drm_mode.h, which this does not include)
inline constexpr uint32_t FLAG_PHSYNC = 1u << 0;
inline constexpr uint32_t FLAG_NHSYNC = 1u << 1;
inline constexpr uint32_t FLAG_PVSYNC = 1u << 2;
inline constexpr uint32_t FLAG_NVSYNC = 1u << 3;
inline constexpr uint32_t FLAG_INTERLACE = 1u << 4;
inline constexpr uint32_t FLAG_DBLSCAN = 1u << 5;
//! The flags that are part of the timing; the others (the 3D layout, the aspect ratio of the
//! picture) are not compared
inline constexpr uint32_t TIMING_FLAGS =
    FLAG_PHSYNC | FLAG_NHSYNC | FLAG_PVSYNC | FLAG_NVSYNC | FLAG_INTERLACE | FLAG_DBLSCAN;

//! A mode's timing, as DRM gives it (drmModeModeInfo); the clock in kHz
struct Timing
{
  int clock{0};
  int hdisplay{0};
  int hsyncStart{0};
  int hsyncEnd{0};
  int htotal{0};
  int vdisplay{0};
  int vsyncStart{0};
  int vsyncEnd{0};
  int vtotal{0};
  uint32_t flags{0};
};

inline bool SameTiming(const Timing& a, const Timing& b)
{
  return a.clock == b.clock && a.hdisplay == b.hdisplay && a.hsyncStart == b.hsyncStart &&
         a.hsyncEnd == b.hsyncEnd && a.htotal == b.htotal && a.vdisplay == b.vdisplay &&
         a.vsyncStart == b.vsyncStart && a.vsyncEnd == b.vsyncEnd && a.vtotal == b.vtotal &&
         (a.flags & TIMING_FLAGS) == (b.flags & TIMING_FLAGS);
}

/*!
 * \brief The 48 Hz timings of CTA-861 (CTA-861-I, table 3; as Linux has them, drm_edid.c), one of
 *        each where two VICs share it (they differ in the aspect ratio of the picture only)
 *
 * Those of 1280x720 (VIC 108 and 109), 1680x720 (110) and 5120x2160 (124) are here too, though
 * none of them is a 24 Hz mode of CTA-861 at twice its clock (their totals are others): Doubled()
 * gives nothing for those sizes.
 */
inline constexpr Timing CTA_48HZ[] = {
    // VIC 108, 109
    {90000, 1280, 2240, 2280, 2500, 720, 725, 730, 750, FLAG_PHSYNC | FLAG_PVSYNC},
    // VIC 110
    {99000, 1680, 2490, 2530, 2750, 720, 725, 730, 750, FLAG_PHSYNC | FLAG_PVSYNC},
    // VIC 111, 112
    {148500, 1920, 2558, 2602, 2750, 1080, 1084, 1089, 1125, FLAG_PHSYNC | FLAG_PVSYNC},
    // VIC 113
    {198000, 2560, 3558, 3602, 3750, 1080, 1084, 1089, 1100, FLAG_PHSYNC | FLAG_PVSYNC},
    // VIC 114, 116
    {594000, 3840, 5116, 5204, 5500, 2160, 2168, 2178, 2250, FLAG_PHSYNC | FLAG_PVSYNC},
    // VIC 115
    {594000, 4096, 5116, 5204, 5500, 2160, 2168, 2178, 2250, FLAG_PHSYNC | FLAG_PVSYNC},
    // VIC 124
    {742500, 5120, 5866, 5954, 6250, 2160, 2168, 2178, 2475, FLAG_PHSYNC | FLAG_PVSYNC},
    // VIC 197, 205
    {2376000, 7680, 10232, 10408, 11000, 4320, 4336, 4356, 4500, FLAG_PHSYNC | FLAG_PVSYNC},
    // VIC 213
    {2970000, 10240, 11732, 11908, 12500, 4320, 4336, 4356, 4950, FLAG_PHSYNC | FLAG_PVSYNC},
};

/*!
 * \brief The timing of 48 Hz (or, with ntsc, 47.952 Hz) made of a 24 Hz one: the same timing at
 *        twice the clock, only where that is a 48 Hz timing of CTA-861 (CTA_48HZ); with ntsc, at the
 *        clock of 48 Hz divided by 1.001 and rounded to the nearest kHz, as Linux makes the 1/1.001
 *        variant (cea_mode_alternate_clock(): 594000 kHz gives 593407 kHz)
 * \param base a mode of exactly 24 Hz (its clock is 24 times its totals), progressive; the 23.976 Hz
 *        variant is not one (its double is 1 kHz from the 47.952 Hz one)
 */
inline std::optional<Timing> Doubled(const Timing& base, bool ntsc)
{
  if (base.clock <= 0 || base.htotal <= 0 || base.vtotal <= 0 ||
      (base.flags & (FLAG_INTERLACE | FLAG_DBLSCAN)) != 0)
    return std::nullopt;
  const int64_t total = static_cast<int64_t>(base.htotal) * base.vtotal;
  if (static_cast<int64_t>(base.clock) * 1000 != 24 * total)
    return std::nullopt;
  Timing doubled = base;
  doubled.clock = base.clock * 2;
  bool cta = false;
  for (const Timing& t : CTA_48HZ)
    cta = cta || SameTiming(doubled, t);
  if (!cta)
    return std::nullopt;
  if (ntsc)
    doubled.clock = static_cast<int>((static_cast<int64_t>(doubled.clock) * 1000 + 500) / 1001);
  return doubled;
}

/*!
 * \brief The 60 Hz timings of CTA-861 that FourFifths() makes a 48 Hz one of (CTA-861-I, table 3; as
 *        Linux has them, drm_edid.c), one of each where several VICs share it: a display names them by
 *        the VIC or in a detailed timing of its own
 */
inline constexpr Timing CTA_60HZ[] = {
    // VIC 16, 76
    {148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, FLAG_PHSYNC | FLAG_PVSYNC},
    // VIC 97, 107
    {594000, 3840, 4016, 4104, 4400, 2160, 2168, 2178, 2250, FLAG_PHSYNC | FLAG_PVSYNC},
    // VIC 102
    {594000, 4096, 4184, 4272, 4400, 2160, 2168, 2178, 2250, FLAG_PHSYNC | FLAG_PVSYNC},
};

/*!
 * \brief The timing of 48 Hz (or, with ntsc, 47.952 Hz) made of a 60 Hz one of CTA-861 (CTA_60HZ): the
 *        same timing at four fifths of the clock (594 MHz gives 475.2); with ntsc, that divided by
 *        1.001 and rounded to the nearest kHz (474725), as Doubled() does
 * \param base a mode of exactly 60 Hz; the 59.94 Hz variant is not one
 */
inline std::optional<Timing> FourFifths(const Timing& base, bool ntsc)
{
  for (const Timing& t : CTA_60HZ)
  {
    if (!SameTiming(base, t))
      continue;
    Timing made = base;
    made.clock = base.clock / 5 * 4;
    if (ntsc)
      made.clock = static_cast<int>((static_cast<int64_t>(made.clock) * 1000 + 500) / 1001);
    return made;
  }
  return std::nullopt;
}

//! The two shapes of the mode, by what it is made of
enum class Shape
{
  //! the display's 60 Hz mode at four fifths of its clock: FourFifths()
  OF_60HZ,
  //! the display's 24 Hz mode at twice its clock, the 48 Hz mode of CTA-861: Doubled()
  OF_24HZ,
};

//! The refresh rate of the mode of the display that a shape is made of
inline constexpr float BaseRate(Shape shape)
{
  return shape == Shape::OF_60HZ ? 60.0f : 24.0f;
}

//! The timing of 48 Hz (with ntsc, 47.952 Hz) that a mode of the display makes, whichever its shape: a
//! mode is of 24 Hz or of 60 Hz, so it makes one or none
inline std::optional<Timing> Made(const Timing& base, bool ntsc)
{
  if (const std::optional<Timing> doubled = Doubled(base, ntsc))
    return doubled;
  return FourFifths(base, ntsc);
}

/*!
 * \brief What the EDID says that a mode it does not announce has to stay inside of
 *
 * Of the range limits (the display descriptor 0xFD) only the lowest rates are kept: a mode of the
 * shape of 60 Hz has fewer lines a second and a lower clock than the 60 Hz mode, which the display
 * announces, so it is under every highest one that its own modes are under.
 */
struct Limits
{
  bool hdmi{false}; //!< it has a vendor block of HDMI (else DisplayPort, or DVI: no limit of TMDS)
  int tmdsKHz{0}; //!< the highest TMDS clock that it says, in kHz
  bool frl{false}; //!< it takes FRL, which carries more
  int minHz{0}; //!< the lowest refresh rate of its range limits; 0: it says none
  int minLineKHz{0}; //!< the lowest line rate of them; 0: it says none
};

//! ... read from the raw EDID
inline Limits LimitsOf(const std::vector<uint8_t>& edid)
{
  Limits limits;
  if (edid.size() < 128)
    return limits;
  for (std::size_t at = 54; at + 18 <= 126; at += 18)
  {
    const uint8_t* d = &edid[at];
    if (d[0] != 0 || d[1] != 0 || d[2] != 0 || d[3] != 0xFD)
      continue;
    // (EDID 1.4: 255 is added to a rate whose flag says so)
    limits.minHz = d[5] + ((d[4] & 0x03) == 0x03 ? 255 : 0);
    limits.minLineKHz = d[7] + ((d[4] & 0x0C) == 0x0C ? 255 : 0);
  }
  for (std::size_t b = 128; b + 128 <= edid.size(); b += 128)
  {
    const uint8_t* e = &edid[b];
    if (e[0] != 0x02)
      continue;
    const unsigned int end = e[2] < 128 ? e[2] : 127;
    for (unsigned int i = 4; i < end;)
    {
      const unsigned int tag = e[i] >> 5;
      const unsigned int length = e[i] & 31;
      const uint8_t* d = e + i + 1;
      if (i + 1 + length > end)
        break;
      int tmds = 0;
      if (tag == 3 && length >= 5 && d[0] == 0x03 && d[1] == 0x0C && d[2] == 0x00)
      {
        // (HDMI 1.4b: Max_TMDS_Clock, in steps of 5 MHz; one that says none takes 165 MHz)
        limits.hdmi = true;
        tmds = length >= 7 && d[6] != 0 ? d[6] * 5000 : 165000;
      }
      else if ((tag == 3 && length >= 7 && d[0] == 0xD8 && d[1] == 0x5D && d[2] == 0xC4) ||
               (tag == 7 && length >= 7 && d[0] == 0x79))
      {
        // (HDMI 2.x: Max_TMDS_Character_Rate, 0 where it is not over 340 MHz; Max_FRL_Rate. In the
        // vendor block or, the same bytes, in the sink capability data block of HDMI 2.1)
        limits.hdmi = true;
        tmds = d[4] * 5000;
        limits.frl = limits.frl || (d[6] >> 4) != 0;
      }
      if (tmds > limits.tmdsKHz)
        limits.tmdsKHz = tmds;
      i += 1 + length;
    }
  }
  return limits;
}

/*!
 * \brief Whether a mode made of the 60 Hz one is inside what the EDID says; nullptr where it is, else
 *        why it is not, for the log
 *
 * A rate is compared with 1 % to spare (a display that says 48 Hz takes 47.952). A display whose 2160p
 * at 60 Hz is YCbCr 4:2:0 only has a TMDS clock under that of the mode, which is where it ends.
 */
inline const char* WithinLimits(const Timing& made, const Limits& limits)
{
  if (made.htotal <= 0 || made.vtotal <= 0)
    return "it is no mode";
  if (limits.hdmi && !limits.frl && made.clock > limits.tmdsKHz)
    return "the display says a lower TMDS clock than that mode needs";
  const double lineKHz = static_cast<double>(made.clock) / made.htotal;
  if (lineKHz * 1000.0 / made.vtotal < limits.minHz * 0.99)
    return "the display says that its refresh rates begin above 48 Hz";
  if (lineKHz < limits.minLineKHz * 0.99)
    return "the display says that its line rates begin above the one of that mode";
  return nullptr;
}

/*!
 * \brief What a resolution of the mode says it is made of (RESOLUTION_INFO::strDoubledFrom): the
 *        place of the display's mode among the connector's, its clock (which tells the shape: Made()),
 *        and 1000 or 1001 (48 or 47.952 Hz)
 */
inline std::string DoubledFrom(int place, int clock, bool ntsc)
{
  return std::to_string(place) + '/' + std::to_string(clock) + (ntsc ? "/1001" : "/1000");
}

//! ... read back; false where text is not one
inline bool ParseDoubledFrom(const std::string& text, int& place, int& clock, bool& ntsc)
{
  const std::size_t first = text.find('/');
  const std::size_t second = first == std::string::npos ? first : text.find('/', first + 1);
  if (second == std::string::npos)
    return false;
  const auto number = [](const std::string& digits, int& value)
  {
    if (digits.empty() || digits.size() > 9 ||
        digits.find_first_not_of("0123456789") != std::string::npos)
      return false;
    value = std::stoi(digits);
    return true;
  };
  int divisor = 0;
  if (!number(text.substr(0, first), place) ||
      !number(text.substr(first + 1, second - first - 1), clock) ||
      !number(text.substr(second + 1), divisor) || clock <= 0 ||
      (divisor != 1000 && divisor != 1001))
    return false;
  ntsc = divisor == 1001;
  return true;
}

//! What became of the mode on the output, as the window system knows it
//! (CWinSystemBase::DoubledModeOutcome()): not known yet, on the output, or refused by the driver
inline constexpr int OUTCOME_PENDING = 0;
inline constexpr int OUTCOME_SHOWN = 1;
inline constexpr int OUTCOME_REFUSED = 2;

//! The frame rates that the mode is for: 48 fps and 48/1.001 (47.952) fps, as Kodi compares rates
//! (MathUtils::FloatEquals(), 0.01)
inline bool Is48(float fps)
{
  return std::fabs(fps - 48.0f) < 0.01f;
}
inline bool Is47952(float fps)
{
  return std::fabs(fps - 48000.0f / 1001.0f) < 0.01f;
}

//! What a display answered for a size and a kind of video
enum class Answer
{
  NONE,
  KEPT,
  REFUSED,
};

//! What there is of one shape of the mode for a video, for Decide()
struct Candidate
{
  //! the display has a mode at that size that it is made of (one that the whitelist has, where the
  //! user has one)
  bool base{false};
  //! what the EDID says against it (WithinLimits()); nullptr: nothing
  const char* limit{nullptr};
  //! what the display answered for it, for that size and kind
  Answer answer{Answer::NONE};
};

//! Kodi's choice for the video and what is known of the display, for Decide()
struct Query
{
  //! videoscreen.hadestry48hz
  bool setting{false};
  float fps{0.0f};
  bool is3D{false};
  //! ... and the display is told of its 3D in a mode that it announces for it, at the rate of Kodi's
  //! choice (CWinSystemBase::StereoIsTold()): it switches to 3D by itself there
  bool told3D{false};
  //! Kodi's choice came from a refresh rate override of advancedsettings.xml, or kept the mode the
  //! display is in as a whole-number multiple (WholeMultiple.h): the user's own rule
  bool byOverride{false};
  bool wholeMultipleKept{false};
  //! Kodi's choice is a mode of the list, progressive, without a 3D layout
  bool progressive2D{false};
  //! ... its refresh rate
  float refresh{0.0f};
  //! the display has a mode at the video's rate at that size: it announces it, and Kodi's choice
  //! is its own
  bool announced{false};
  //! the two shapes of the mode
  Candidate of60;
  Candidate of24;
  //! the display is known by its EDID
  bool known{false};
  //! a question is open for another display, size, kind or shape
  bool otherAsked{false};
  //! one shape was refused since this video began: the other is asked with the next one
  bool justRefused{false};
};

enum class Verdict
{
  //! Kodi's choice stays
  NO,
  //! the 48 Hz mode, which the display took
  USE,
  //! the 48 Hz mode, with the question
  ASK,
};

struct Decision
{
  Verdict verdict{Verdict::NO};
  //! why, for the log
  const char* why{""};
  //! which one, for USE and ASK
  Shape shape{Shape::OF_60HZ};
};

//! Whether a video gets the 48 Hz mode. With the setting off (its default), nothing else is read.
inline Decision Decide(const Query& q)
{
  if (!q.setting)
    return {Verdict::NO, "off"};
  if (!Is48(q.fps) && !Is47952(q.fps))
    return {Verdict::NO, "the video is not of 47.952 or 48 fps"};
  if (q.is3D && q.told3D)
    return {Verdict::NO, "a 3D video, and the display switches to 3D by itself in a mode that it "
                         "announces for it (\"Switch the display to 3D (HDMI)\": \"Automatic, keep "
                         "2160p\" or \"Off\" leaves that to its remote)"};
  if (q.byOverride)
    return {Verdict::NO, "a refresh rate override of advancedsettings.xml chose the mode"};
  if (q.wholeMultipleKept)
    return {Verdict::NO, "the mode the display is in is kept as a whole-number multiple"};
  if (!q.progressive2D)
    return {Verdict::NO, "Kodi's choice is not a progressive 2D mode of the display"};
  if (q.refresh > 0.0f)
  {
    const float times = q.refresh / q.fps;
    const float whole = std::round(times);
    if (whole >= 1.0f && std::fabs(times - whole) < 0.001f)
      return {Verdict::NO, "Kodi's choice shows each picture the same number of times already"};
  }
  if (q.announced)
    return {Verdict::NO, "the display announces a mode at the video's rate at that size"};
  if (!q.of60.base && !q.of24.base)
    return {Verdict::NO, "the display has no 60 Hz mode of CTA-861 at that size, nor a 24 Hz one whose "
                         "48 Hz mode CTA-861 has (in the whitelist, where there is one)"};
  if (!q.known)
    return {Verdict::NO, "the display is not known by its EDID"};

  // One that the display kept, then one that it was not asked about, the shape of 60 Hz first each
  // time: it needs less clock
  const auto has = [](const Candidate& c, Answer answer) { return c.base && c.answer == answer; };
  if (has(q.of60, Answer::KEPT))
    return {Verdict::USE, "the display kept it", Shape::OF_60HZ};
  if (has(q.of24, Answer::KEPT))
    return {Verdict::USE, "the display kept it", Shape::OF_24HZ};
  const bool ask60 = has(q.of60, Answer::NONE) && !q.of60.limit;
  const bool ask24 = has(q.of24, Answer::NONE) && !q.of24.limit;
  if (!ask60 && !ask24)
  {
    if (has(q.of60, Answer::REFUSED) || has(q.of24, Answer::REFUSED))
      return {Verdict::NO, "the display did not keep it (refused, no answer, or the driver did not "
                           "take it); turn the setting off and on to ask again"};
    return {Verdict::NO, q.of60.base && q.of60.limit ? q.of60.limit : q.of24.limit};
  }
  if (q.justRefused)
    return {Verdict::NO, "one shape of 48 Hz was not kept in this video: the other one is asked with "
                         "the next video of 47.952 or 48 fps"};
  if (q.otherAsked)
    return {Verdict::NO, "a question about another mode is open"};
  return {Verdict::ASK, "the first time on this display at this size: it is asked",
          ask60 ? Shape::OF_60HZ : Shape::OF_24HZ};
}

//! The key of an answer: the display (the SHA-256 of its EDID), the size, SDR or HDR (the video
//! gets the mode with its own signal, which is asked about apart), and the shape, which the 48 Hz
//! mode of CTA-861 does not say (the answers kept before there were two)
inline std::string KeyOf(
    const std::string& display, int width, int height, bool hdr, Shape shape = Shape::OF_24HZ)
{
  return display + '/' + std::to_string(width) + 'x' + std::to_string(height) +
         (hdr ? "/HDR" : "/SDR") + (shape == Shape::OF_60HZ ? "/of-60-Hz" : "");
}

/*!
 * \brief The answers of the displays, kept as text: one line of key, tab, "kept" or "refused"
 */
class CAnswers
{
public:
  Answer Of(const std::string& key) const
  {
    const auto it = m_answers.find(key);
    return it == m_answers.end() ? Answer::NONE : it->second;
  }

  //! \return whether it changed
  bool Set(const std::string& key, Answer answer)
  {
    if (key.empty() || answer == Answer::NONE || Of(key) == answer)
      return false;
    m_answers[key] = answer;
    return true;
  }

  //! \return whether there was any
  bool Forget()
  {
    const bool any = !m_answers.empty();
    m_answers.clear();
    return any;
  }

  bool Empty() const { return m_answers.empty(); }

  std::string Text() const
  {
    std::string text;
    for (const auto& [key, answer] : m_answers)
      text += key + '\t' + (answer == Answer::KEPT ? "kept" : "refused") + '\n';
    return text;
  }

  //! What a Text() was, read back; a line that is not one is left out
  void Parse(const std::string& text)
  {
    m_answers.clear();
    std::size_t at = 0;
    while (at < text.size())
    {
      std::size_t end = text.find('\n', at);
      if (end == std::string::npos)
        end = text.size();
      std::string line = text.substr(at, end - at);
      at = end + 1;
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      const std::size_t tab = line.find('\t');
      if (tab == std::string::npos || tab == 0 || line.find('\t', tab + 1) != std::string::npos)
        continue;
      const std::string value = line.substr(tab + 1);
      if (value == "kept")
        m_answers[line.substr(0, tab)] = Answer::KEPT;
      else if (value == "refused")
        m_answers[line.substr(0, tab)] = Answer::REFUSED;
    }
  }

private:
  std::map<std::string, Answer> m_answers;
};

//! The first place of a resolution made here: after any place that a list of modes reaches
//! (Resolution.h, RES_HADES_DOUBLED)
inline constexpr int FIRST_DOUBLED = 0x48000;
//! At most this many are made while Kodi runs (a handful: one for each size, rate and choice of
//! Kodi that a video got)
inline constexpr std::size_t MAX_DOUBLED = 4096;

/*!
 * \brief The resolutions made, each at a place of its own from FIRST_DOUBLED on: a loop over the
 *        resolutions of the list (up to its size) never meets one
 *
 * One is never changed or taken away once made, so that what a reader was given of it stays valid
 * (CDisplaySettings::GetResolutionInfo() gives a reference, as of the list). One made with a list of
 * the display that has been replaced since is stale: its mode is the place of a mode of that list.
 * The caller holds its own lock around each call.
 */
template<typename Info>
class CDoubledModes
{
public:
  static bool Is(int res) { return res >= FIRST_DOUBLED; }

  /*!
   * \param identity what it is made of (the same one, made again of the same list, is the same)
   * \param fallback Kodi's own choice for the video, which it stands in for
   * \param start the choice that it was made for, of its size (Kodi's own choice, or for native
   *        Dolby Vision the one without it), from which a choice made in it goes on
   * \param current the place of the mode that the display is in (-1 for none): where it is the
   *        same one, made with this list, it is the place, which stands in for fallback from start
   *        now. The display does not change mode for the same one: chosen again from it, Kodi's own
   *        choice may be another one, as it goes on from the mode that the display is in.
   * \return its place; -1 where no more can be made
   */
  int Add(const Info& info, const std::string& identity, int fallback, int start, int current)
  {
    if (Entry* e = EntryOf(current); e && e->generation == m_generation && e->identity == identity)
    {
      e->fallback = fallback;
      e->start = start;
      return current;
    }
    for (std::size_t i = 0; i < m_made.size(); ++i)
      if (m_made[i].generation == m_generation && m_made[i].identity == identity &&
          m_made[i].fallback == fallback && m_made[i].start == start)
        return FIRST_DOUBLED + static_cast<int>(i);
    if (m_made.size() >= MAX_DOUBLED)
      return -1;
    m_made.push_back({info, identity, fallback, start, m_generation});
    return FIRST_DOUBLED + static_cast<int>(m_made.size() - 1);
  }

  //! What a place has; nullptr where it is not one that was made
  const Info* Of(int res) const
  {
    const Entry* e = EntryOf(res);
    return e ? &e->info : nullptr;
  }

  //! It was made with the list that the display has now
  bool Live(int res) const
  {
    const Entry* e = EntryOf(res);
    return e && e->generation == m_generation;
  }

  //! Kodi's own choice that it stands in for; res itself where res is not one that was made
  int FallbackOf(int res) const
  {
    const Entry* e = EntryOf(res);
    return e ? e->fallback : res;
  }

  //! The choice that it was made for; res itself where res is not one that was made
  int StartOf(int res) const
  {
    const Entry* e = EntryOf(res);
    return e ? e->start : res;
  }

  //! The list of the display was made again
  void NewList() { ++m_generation; }

  std::size_t Size() const { return m_made.size(); }

private:
  struct Entry
  {
    Info info;
    std::string identity;
    int fallback;
    int start;
    unsigned int generation;
  };

  const Entry* EntryOf(int res) const
  {
    if (!Is(res) || static_cast<std::size_t>(res - FIRST_DOUBLED) >= m_made.size())
      return nullptr;
    return &m_made[static_cast<std::size_t>(res - FIRST_DOUBLED)];
  }

  Entry* EntryOf(int res)
  {
    return const_cast<Entry*>(static_cast<const CDoubledModes*>(this)->EntryOf(res));
  }

  std::deque<Entry> m_made;
  unsigned int m_generation{0};
};

} // namespace KODI::WINDOWING::MODE48
