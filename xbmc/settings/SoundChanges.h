/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

/*!
 * \file
 * \brief Hades: what the user set that changes the sound of what plays now, for the player information.
 *
 * As PictureDefaults.h does for the picture: a level left up for another film, a delay kept with a video
 * or an equalizer that is on make the sound another one, and nothing said so. Only what changes this
 * sound is said. Most of it works on the sound that this device decodes: with passthrough the receiver
 * has the stream as it is, and only its delay and the level of its dialogue are Hades' to change. The
 * levels of a downmix count where there is one: a centre channel with no speaker of its own. Nothing of
 * Kodi is here: the caller reads the settings, and a host test runs it.
 */
namespace KODI::SETTINGS::SOUND
{

//! The settings and the sound that plays, as they are now
struct Now
{
  //! The device decodes it: false where the stream passes through as it is
  bool decoded = false;
  //! What plays, by the channels of its layout, and the speakers it goes out on
  bool dolbyDigital = false; //!< AC-3 or E-AC-3, whose decoder applies their compression
  int channels = 0;
  bool front = false; //!< it has a left and a right front channel
  bool centre = false; //!< ... a centre one
  bool lfe = false; //!< ... and an LFE one
  int speakers = 0;
  bool centreSpeaker = false;
  bool lfeSpeaker = false;
  bool trackCentre = false; //!< the track says the level of its centre in a downmix

  // the settings of the video
  float amplification = 0.0f; //!< dB
  int videoCentre = 0; //!< dB
  float delay = 0.0f; //!< seconds; above 0 the sound is ahead, as in the player's own dialog
  // the settings of Settings > System > Audio
  int compression = 100; //!< percent
  double centreLevel = 0.0; //!< dB
  bool useTrackCentre = true;
  int lfeLevel = 0; //!< percent of the LFE in a downmix
  bool upmix = false;
  bool dialogueSent = false; //!< passthrough sends another level of the dialogue than the stream's
  // the menu "Equalizer, room and speakers"
  bool equalizer = false;
  bool room = false;
  bool tuned = false; //!< the size, level or distance of the speakers
};

//! The words of a line, in the language of the interface: a string of Kodi, with its {0:s} filled
using Words = std::function<std::string(uint32_t id, const std::string& value)>;

//! At most this many are named in the line; the rest are counted ("+2")
constexpr size_t LINE_WORDS = 3;

//! A level as the line says it: "+3 dB", "-1.5 dB"
inline std::string Decibels(double db)
{
  const long tenths = std::lround(std::fabs(db) * 10.0);
  std::string text = (db < 0.0 ? "-" : "+") + std::to_string(tenths / 10);
  if (tenths % 10)
    text += "." + std::to_string(tenths % 10);
  return text + " dB";
}

//! Seconds with three decimals and no sign: the words say which way
inline std::string Seconds(double seconds)
{
  const long ms = std::lround(std::fabs(seconds) * 1000.0);
  std::string rest = std::to_string(ms % 1000);
  rest.insert(0, 3 - rest.size(), '0');
  return std::to_string(ms / 1000) + "." + rest;
}

/*!
 * \brief What changes the sound, one entry each: first what the user hears most
 */
inline std::vector<std::string> Changes(const Now& now, const Words& word)
{
  std::vector<std::string> out;
  const auto say = [&out, &word](uint32_t id, const std::string& value = "")
  { out.push_back(word(id, value)); };

  if (now.decoded)
  {
    if (now.equalizer)
      say(67411);
    if (now.room)
      say(67412);
    if (now.tuned)
      say(67413);
    if (std::lround(now.amplification * 10.0f) != 0)
      say(67414, Decibels(now.amplification));
    // (swresample folds a centre into the front speakers at the level of the settings only where the
    // sound has front channels too: a mono one keeps its own)
    if (now.centre && now.front && !now.centreSpeaker)
    {
      const double level = now.videoCentre + now.centreLevel;
      if (std::lround(level * 10.0) != 0)
        say(67415, Decibels(level));
      if (now.trackCentre && !now.useTrackCentre)
        say(67416);
    }
    if (now.lfe && !now.lfeSpeaker && now.lfeLevel > 0)
      say(67418, std::to_string(now.lfeLevel) + " %");
    if (now.dolbyDigital && now.compression != 100)
      say(67417, std::to_string(now.compression) + " %");
    if (now.upmix && now.channels == 2 && now.speakers > 2)
      say(67419);
  }
  else if (now.dialogueSent)
    say(67420);
  // (the player holds the picture for it: also with passthrough)
  if (std::lround(now.delay * 1000.0f) != 0)
    say(now.delay < 0.0f ? 67421 : 67422, Seconds(now.delay));
  return out;
}

//! The line of the player information; empty where nothing of the user changes the sound
inline std::string Line(const std::vector<std::string>& changes)
{
  std::string line;
  for (size_t i = 0; i < changes.size() && i < LINE_WORDS; ++i)
    line += (i ? ", " : "") + changes[i];
  if (changes.size() > LINE_WORDS)
    line += " +" + std::to_string(changes.size() - LINE_WORDS);
  return line;
}

} // namespace KODI::SETTINGS::SOUND
