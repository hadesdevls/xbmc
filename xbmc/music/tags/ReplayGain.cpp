/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ReplayGain.h"

#include "utils/StringUtils.h"

#include <charconv>
#include <cstdint>
#include <optional>
#include <string_view>
#include <system_error>

#include <stdlib.h>

namespace
{
// The tags of Opus lead to -23 LUFS and those of ReplayGain to -18
constexpr float R128_TO_REPLAYGAIN = 5.0f;

// A whole number of 1/256 dB in up to six characters. Anything else is no gain: "-6.20 dB" is not -6.
std::optional<float> ParseR128Gain(std::string_view text)
{
  if (text.size() > 6)
    return std::nullopt;
  if (text.starts_with('+') && !text.starts_with("+-"))
    text.remove_prefix(1);

  int16_t gain{};
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), gain);
  if (error != std::errc{} || end != text.data() + text.size())
    return std::nullopt;
  return static_cast<float>(gain) / 256.0f + R128_TO_REPLAYGAIN;
}
} // namespace

static bool TypeIsValid(ReplayGain::Type aType)
{
  return (aType > ReplayGain::NONE && aType <= ReplayGain::TRACK);
}

static int index(ReplayGain::Type aType)
{
  return static_cast<int>(aType) - 1;
}

///////////////////////////////////////////////////////////////
// class ReplayGain
///////////////////////////////////////////////////////////////

const ReplayGain::Info& ReplayGain::Get(Type aType) const
{
  if (TypeIsValid(aType))
    return m_data[index(aType)];

  static Info invalid;
  return invalid;
}

const ReplayGain::Info& ReplayGain::GetOrOther(Type type) const
{
  return Get(type).HasGain() ? Get(type) : Get(type == ALBUM ? TRACK : ALBUM);
}

void ReplayGain::Set(Type aType, const Info& aInfo)
{
  if (TypeIsValid(aType))
    m_data[index(aType)] = aInfo;
}

void ReplayGain::ParseGain(Type aType, const std::string& aStrGain)
{
  if (TypeIsValid(aType))
    m_data[index(aType)].SetGain(aStrGain);
}

void ReplayGain::SetGain(Type aType, float aGain)
{
  if (TypeIsValid(aType))
    m_data[index(aType)].SetGain(aGain);
}

void ReplayGain::ParsePeak(Type aType, const std::string& aStrPeak)
{
  if (TypeIsValid(aType))
    m_data[index(aType)].SetPeak(aStrPeak);
}

void ReplayGain::SetPeak(Type aType, float aPeak)
{
  if (TypeIsValid(aType))
    m_data[index(aType)].SetPeak(aPeak);
}

void ReplayGain::SetOpusGain(const std::string& track, const std::string& album, int headerGain)
{
  if (Get(TRACK).HasGain() || Get(ALBUM).HasGain())
    return;

  if (const auto gain = ParseR128Gain(album))
    SetGain(ALBUM, *gain);
  if (const auto gain = ParseR128Gain(track))
  {
    SetGain(TRACK, *gain);
    // A header with a gain has that of the album already: the tag of the track is the difference
    if (headerGain != 0 && !Get(ALBUM).HasGain())
      SetGain(ALBUM, R128_TO_REPLAYGAIN);
  }
}

std::string ReplayGain::Get() const
{
  if (!Get(ALBUM).Valid() && !Get(TRACK).Valid())
    return std::string();

  std::string rg;
  if (Get(ALBUM).Valid())
    rg = StringUtils::Format("{:.3f},{:.3f},", Get(ALBUM).Gain(), Get(ALBUM).Peak());
  else
    rg = "-1000, -1,";
  if (Get(TRACK).Valid())
    rg += StringUtils::Format("{:.3f},{:.3f}", Get(TRACK).Gain(), Get(TRACK).Peak());
  else
    rg += "-1000, -1";
  return rg;
}

void ReplayGain::Set(const std::string& strReplayGain)
{
  std::vector<std::string> values = StringUtils::Split(strReplayGain, ",");
  if (values.size() == 4)
  {
    ParseGain(ALBUM, values[0]);
    ParsePeak(ALBUM, values[1]);
    ParseGain(TRACK, values[2]);
    ParsePeak(TRACK, values[3]);
  }
}

ReplayGain ReplayGain::OfSong(const ReplayGain& file, const ReplayGain& song, bool part)
{
  ReplayGain gain = file;
  if (song.Get(ALBUM).Valid() && !file.Get(ALBUM).Valid())
    gain.Set(ALBUM, song.Get(ALBUM));
  else if (part && !file.Get(ALBUM).HasGain())
    gain.Set(ALBUM, file.Get(TRACK));
  if (song.Get(TRACK).Valid() && (part || !file.Get(TRACK).Valid()))
    gain.Set(TRACK, song.Get(TRACK));
  return gain;
}

///////////////////////////////////////////////////////////////
// class ReplayGain::Info
///////////////////////////////////////////////////////////////

void ReplayGain::Info::SetGain(float aGain)
{
  m_gain = aGain;
}

void ReplayGain::Info::SetGain(const std::string& aStrGain)
{
  SetGain(static_cast<float>(atof(aStrGain.c_str())));
}

float ReplayGain::Info::Gain() const
{
  return m_gain;
}

void ReplayGain::Info::SetPeak(const std::string& aStrPeak)
{
  SetPeak(static_cast<float>(atof(aStrPeak.c_str())));
}

void ReplayGain::Info::SetPeak(float aPeak)
{
  m_peak = aPeak;
}

float ReplayGain::Info::Peak() const
{
  return m_peak;
}

bool ReplayGain::Info::HasGain() const
{
  return m_gain != REPLAY_GAIN_NO_GAIN;
}

bool ReplayGain::Info::HasPeak() const
{
  return m_peak != REPLAY_GAIN_NO_PEAK;
}

bool ReplayGain::Info::Valid() const
{
  return HasPeak() && HasGain();
}
