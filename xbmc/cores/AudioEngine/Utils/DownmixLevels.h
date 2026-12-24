/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: the level at which a downmix mixes the centre channel into the front ones, for whoever plays
// 5.1 or 7.1 on a TV, a stereo sound bar or headphones.
//
// Kodi takes the centre level that the track asks for (FFmpeg's AV_FRAME_DATA_DOWNMIX_INFO: AC-3's
// cmixlev, E-AC-3's), or -3 dB for a track that asks for none, and adds the level of the video (its
// audio settings, in steps of 1 dB, kept in the library as a whole number). Hades adds, in Settings >
// System > Audio, a level in steps of 0.5 dB (audiooutput.hadescentrelevel), and the choice not to take
// the track's (audiooutput.hadesdownmixlevels). The engine's resampler uses the level only where it
// downmixes (swresample's center_mix_level): sound that is passed through, or that plays on as many
// speakers as it has, does not change. With the track's level taken and 0.0 dB, the level is Kodi's own
// expression, bit for bit.
//
// Hades: the surround channels are mixed at the level that the track asks for as well (AC-3's surmixlev,
// E-AC-3's Lo/Ro one: FFmpeg's AVDownmixInfo::surround_mix_level, -3, -4.5 or -6 dB, or left out), or at
// -3 dB, swresample's own, for a track that asks for none. Before, every downmix took -3 dB, whatever the
// track asked for. The settings above are of the centre (the dialogue) and leave it as the track has it. The
// track's Lt/Rt levels are those of a downmix encoded for a matrix decoder (Dolby Surround, Pro Logic),
// which the engine never makes (swresample's matrix encoding is none: its downmix is Lo/Ro), so they are not
// taken. The same levels go for a track played as music (MusicLevels()).

#include <cmath>
#include <cstdio>
#include <limits>
#include <optional>
#include <string>

namespace KODI::AE::DOWNMIX
{

//! The centre level of a downmix, as a gain
inline double CentreMixLevel(std::optional<double> trackLevel,
                             bool useTrackLevel,
                             int videoDb,
                             double settingDb)
{
  const double clev = trackLevel && useTrackLevel ? *trackLevel : M_SQRT1_2;
  const double curDB = 20 * log10(clev);
  return pow(10, (curDB + videoDb + settingDb) / 20);
}

//! The surround level of a downmix, as a gain: the track's, or -3 dB for a track that asks for none
inline double SurroundMixLevel(std::optional<double> trackLevel)
{
  return trackLevel ? *trackLevel : M_SQRT1_2;
}

//! Whether a surround level is swresample's own, -3 dB. swresample keeps its levels as floats (its
//! option surround_mix_level), and FFmpeg gives the AC-3 levels as floats (ff_ac3_gain_levels), so a
//! track's -3 dB and M_SQRT1_2 are the same level to it
inline bool IsEngineSurround(double level)
{
  return static_cast<float>(level) == static_cast<float>(M_SQRT1_2);
}

//! The levels of a downmix of a track played as music (no levels of a video): false where they are
//! the engine's own (-3 dB both: the track asks for none and the setting is 0.0 dB), and so not given
inline bool MusicLevels(bool trackHasLevels,
                        double trackCentre,
                        double trackSurround,
                        bool useTrackLevel,
                        double settingDb,
                        double& centre,
                        double& surround)
{
  if (!trackHasLevels && settingDb == 0.0)
    return false;
  const std::optional<double> c =
      trackHasLevels ? std::optional<double>(trackCentre) : std::nullopt;
  centre = CentreMixLevel(c, useTrackLevel, 0, settingDb);
  surround = SurroundMixLevel(trackHasLevels ? std::optional<double>(trackSurround) : std::nullopt);
  return true;
}

//! Whether a centre level is not the one Kodi would use: the track's set aside, or a level of the
//! setting
inline bool HadesLevel(std::optional<double> trackLevel, bool useTrackLevel, double settingDb)
{
  return settingDb != 0.0 || (trackLevel && !useTrackLevel);
}

//! What kodi.log says of it
inline std::string Describe(std::optional<double> trackLevel,
                            bool useTrackLevel,
                            int videoDb,
                            double settingDb,
                            double level)
{
  const auto db = [](double gain)
  { return gain > 0 ? 20 * log10(gain) : -std::numeric_limits<double>::infinity(); };
  char from[160];
  if (!trackLevel)
    std::snprintf(from, sizeof(from), "-3.0 dB (the track asks for none)");
  else if (useTrackLevel)
    std::snprintf(from, sizeof(from), "%.1f dB, the track's", db(*trackLevel));
  else
    std::snprintf(
        from, sizeof(from),
        "-3.0 dB (the track's %.1f dB set aside: setting \"audiooutput.hadesdownmixlevels\")",
        db(*trackLevel));
  char line[400];
  std::snprintf(
      line, sizeof(line),
      "in a downmix, the centre is mixed at %.1f dB: %s, %+d dB of the video, %+.1f dB of "
      "the setting \"audiooutput.hadescentrelevel\"",
      db(level), from, videoDb, settingDb);
  return line;
}

//! What kodi.log says of a surround level that is the track's and not -3 dB
inline std::string DescribeSurround(double level)
{
  char line[200];
  if (level > 0)
    std::snprintf(line, sizeof(line),
                  "in a downmix, the surround channels are mixed at %.1f dB, the track's",
                  20 * log10(level));
  else
    std::snprintf(line, sizeof(line),
                  "in a downmix, the surround channels are left out, as the track asks");
  return line;
}

} // namespace KODI::AE::DOWNMIX
