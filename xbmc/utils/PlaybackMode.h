/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

namespace KODI::UTILS
{

//! What the output says about the video that plays, as the window system publishes it
//! (hades.src.hdrtype, hades.out.hdrtype, hades.dv.layers, hades.out.mode)
struct PlaybackModeInfo
{
  std::string source; //!< what the video is: dolbyvision, hdr10, hdr10plus, hlg, sdr, or empty
  std::string output; //!< what the display is sent: the same words, or empty if not known
  std::string layers; //!< of Dolby Vision sent as such: FEL, MEL, BL, ...
  std::string mode; //!< the mode of the display, "3840x2160 @ 23.976 Hz", or empty
};

//! The name of a kind of picture; these are names of formats, the same in every language
inline std::string PlaybackModeFormatName(const std::string& kind)
{
  if (kind == "dolbyvision")
    return "Dolby Vision";
  if (kind == "hdr10")
    return "HDR10";
  if (kind == "hdr10plus")
    return "HDR10+";
  if (kind == "hlg")
    return "HLG";
  if (kind == "sdr")
    return "SDR";
  return {};
}

/*!
 * \brief The refresh rate of a display mode as the kernel takes it (drm_mode_vrefresh(), Linux
 *        7.3): its pixel clock over its total pixels, twice that for an interlaced mode (a rate in
 *        fields, as 1080i50 is named), half of it for a double-scanned one, and divided by its
 *        vscan where that is above 1; 0 for a mode without a timing
 * \param clockKHz the pixel clock in kHz, as drmModeModeInfo::clock
 */
inline double ModeRefresh(uint32_t clockKHz,
                          uint32_t htotal,
                          uint32_t vtotal,
                          bool interlaced,
                          bool doubleScan,
                          uint32_t vscan)
{
  if (!htotal || !vtotal)
    return 0.0;
  const double fields = interlaced ? 2.0 : 1.0;
  const double scans = (doubleScan ? 2.0 : 1.0) * (vscan > 1 ? vscan : 1);
  return clockKHz * 1000.0 * fields / (static_cast<double>(htotal) * vtotal * scans);
}

/*!
 * \brief A display mode as the player information and the notice of the playback mode say it:
 *        "3840x2160 @ 23.976 Hz", and an interlaced mode with an "i" and its rate in fields
 *        ("1920x1080i @ 50.000 Hz"); empty for a mode without a timing
 */
inline std::string ModeText(uint32_t width,
                            uint32_t height,
                            uint32_t clockKHz,
                            uint32_t htotal,
                            uint32_t vtotal,
                            bool interlaced,
                            bool doubleScan,
                            uint32_t vscan)
{
  const double hz = ModeRefresh(clockKHz, htotal, vtotal, interlaced, doubleScan, vscan);
  if (!(hz > 0.0))
    return {};
  char text[64];
  std::snprintf(text, sizeof(text), "%ux%u%s @ %.3f Hz", width, height, interlaced ? "i" : "", hz);
  return text;
}

/*!
 * \brief A mode whose refresh follows a video at its own rate with VRR, said with the rate of the
 *        flips that the display gets and shows in its own information: "2560x1440 @ 71.928 Hz
 *        (VRR)" in a mode of 359.999 Hz; empty without a rate
 */
inline std::string VrrModeText(uint32_t width, uint32_t height, double hz)
{
  if (!(hz > 0.0))
    return {};
  char text[64];
  std::snprintf(text, sizeof(text), "%ux%u @ %.3f Hz (VRR)", width, height, hz);
  return text;
}

//! \brief One line that says in which mode the video plays: "Dolby Vision, FEL, 3840x2160 @
//!        23.976 Hz"; "Dolby Vision to HDR10" where a Dolby Vision video is sent as HDR10. Empty
//!        while the output is not known. Plain characters, as the public texts of the project
//!        write (commas and a word, no middle dots or arrows).
//! \param between how two formats are joined, {0} the video's and {1} the one sent: the string of
//!        Hades in the language of the interface ("de {0} a {1}" in Spanish); "{0} to {1}" where
//!        it lacks either of the two
inline std::string DescribePlaybackMode(const PlaybackModeInfo& info,
                                        const std::string& between = "{0} to {1}")
{
  const std::string out = PlaybackModeFormatName(info.output);
  if (out.empty())
    return {};
  const std::string src = PlaybackModeFormatName(info.source);
  std::string text = out;
  if (!src.empty() && src != out)
  {
    const bool usable =
        between.find("{0}") != std::string::npos && between.find("{1}") != std::string::npos;
    text = usable ? between : "{0} to {1}";
    const size_t first = text.find("{0}");
    text.replace(first, 3, src);
    const size_t second = text.find("{1}", first + src.size());
    text.replace(second == std::string::npos ? text.find("{1}") : second, 3, out);
  }
  if (info.output == "dolbyvision" && (info.layers == "FEL" || info.layers == "MEL"))
    text += ", " + info.layers;
  if (!info.mode.empty())
    text += ", " + info.mode;
  return text;
}

//! \brief Says once per video, a little after it has begun, what the mode is.
//!
//! A video begins with each start of a playback (\a started changes: the window system counts the
//! playbacks whose first picture or sound came out, GUI_MSG_PLAYBACK_AVSTARTED). The next video of
//! a playlist is one too: the player opens it without stopping, and whether a video plays does not
//! change between the two. The output settles after the start (the display changes its mode,
//! Dolby Vision begins): the mode is told when the same text has been the output's for SETTLE_MS.
//! It is not told again until the next video begins, nor if the output stays unknown for
//! GIVE_UP_MS after the start, nor while no video plays (the output of the menus is no mode of a
//! video).
class CPlaybackModeAnnouncer
{
public:
  static constexpr uint32_t SETTLE_MS = 1500;
  static constexpr uint32_t GIVE_UP_MS = 8000;

  //! \param nowMs a clock in ms that goes forward (may wrap)
  //! \param playing whether a video plays
  //! \param started a number that changes with each video that begins (0 before the first)
  //! \param between how two formats are joined (DescribePlaybackMode())
  //! \return the text to show, or empty if there is nothing to show now
  std::string Update(uint32_t nowMs,
                     bool playing,
                     unsigned int started,
                     const PlaybackModeInfo& info,
                     const std::string& between = "{0} to {1}")
  {
    if (started != m_started)
    {
      // a video began: its mode is told once, when its output has settled
      m_started = started;
      m_active = true;
      m_begin = nowMs;
      m_known = false;
    }
    if (!playing || !m_active)
      return {};
    const std::string text = DescribePlaybackMode(info, between);
    if (text.empty())
    {
      m_known = false;
      if (static_cast<uint32_t>(nowMs - m_begin) >= GIVE_UP_MS)
        m_active = false;
      return {};
    }
    if (!m_known || text != m_lastText)
    {
      // a change of what the output is restarts the wait: the text that counts is the last one
      m_known = true;
      m_since = nowMs;
      m_lastText = text;
    }
    if (static_cast<uint32_t>(nowMs - m_since) < SETTLE_MS)
      return {};
    m_active = false;
    return text;
  }

private:
  bool m_active{false}; //!< a video began, and its mode has not been told yet
  bool m_known{false};
  unsigned int m_started{0};
  uint32_t m_begin{0};
  uint32_t m_since{0};
  std::string m_lastText;
};

} // namespace KODI::UTILS
