/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file DiscPipLevels.h
 * \brief Hades: how loud the film and its commentary are while both are heard (CDiscPipSound): what
 *        the commentary's stream says of it, and the mixing itself.
 *
 * The one who makes a disc lowers the film under the commentary with the numbers that the stream of
 * the commentary carries in each frame. They are read here from the frame (FFmpeg reads past them),
 * brought in little by little, and the sum is kept within the scale by lowering all of it together.
 */

#include "cores/AudioEngine/Utils/AEChannelData.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace KODI::DISCPIP
{
//! The speakers that a commentary can have a number for: those of table 7-10 of ETSI TS 102 114, in
//! its order (of a pair, the left one first)
enum Speaker : uint8_t
{
  CENTRE,
  LEFT,
  RIGHT,
  LEFT_SURROUND,
  RIGHT_SURROUND,
  LFE,
  CENTRE_SURROUND,
  LEFT_HEIGHT,
  RIGHT_HEIGHT,
  LEFT_REAR,
  RIGHT_REAR,
  CENTRE_HEIGHT,
  OVER_HEAD,
  LEFT_OF_CENTRE,
  RIGHT_OF_CENTRE,
  LEFT_WIDE,
  RIGHT_WIDE,
  LEFT_SIDE,
  RIGHT_SIDE,
  LFE2,
  LEFT_HEIGHT_SIDE,
  RIGHT_HEIGHT_SIDE,
  CENTRE_HEIGHT_REAR,
  LEFT_HEIGHT_REAR,
  RIGHT_HEIGHT_REAR,
  SPEAKERS
};

//! The numbers of a commentary for a film with these speakers, as amplitudes
struct LevelSet
{
  uint32_t speakers{0}; //!< 1 << Speaker of each one that there is a number for
  std::array<float, SPEAKERS> film{}; //!< of the film in each of them
  //! of each channel of the commentary in each of them (Levels::placed)
  std::array<std::array<float, SPEAKERS>, 2> commentary{};

  bool Has(Speaker speaker) const { return (speakers >> speaker & 1) != 0; }
  bool operator==(const LevelSet&) const = default;
};

//! What a frame of the commentary says of the mix. As it is here: both as they are
struct Levels
{
  std::vector<LevelSet> sets; //!< for one film or another: Route() takes the one for the film
  float commentary{1.0f}; //!< of all the commentary
  float angle{0.0f}; //!< where a commentary of one channel is, in degrees clockwise from the centre
  unsigned int placed{
      0}; //!< the sets say where so many channels of the commentary go; 0: they do not

  bool operator==(const Levels&) const = default;
};

inline float FromDb(float db)
{
  return std::pow(10.0f, db / 20.0f);
}

namespace DETAIL
{
class CBits
{
public:
  explicit CBits(std::span<const uint8_t> data) : m_data(data) {}
  uint32_t Get(unsigned int bits)
  {
    uint32_t value{0};
    for (; bits > 0; --bits, ++m_pos)
    {
      if (m_pos / 8 >= m_data.size())
      {
        m_ok = false;
        return 0;
      }
      value = value << 1 | (m_data[m_pos / 8] >> (7 - m_pos % 8) & 1);
    }
    return value;
  }
  void Skip(size_t bits)
  {
    m_pos += bits;
    m_ok = m_ok && m_pos <= m_data.size() * 8;
  }
  bool Flag() { return Get(1) != 0; }
  bool Ok() const { return m_ok; }

private:
  std::span<const uint8_t> m_data;
  size_t m_pos{0};
  bool m_ok{true};
};

//! pgmscl and extpgmscl: 0 is silence, 1 to 63 are -50 to 12 dB
inline float Scale(uint32_t code)
{
  return code == 0 ? 0.0f : FromDb(static_cast<float>(code) - 51.0f);
}

//! extpgmlscl and the others of one channel each
inline float ChannelScale(uint32_t code)
{
  constexpr std::array<int8_t, 15> DB{-1,  -2,  -3,  -4,  -5,  -6,  -8, -10,
                                      -12, -14, -16, -19, -22, -25, -28};
  return code < DB.size() ? FromDb(DB[code]) : 0.0f;
}

//! nuMainAudioScaleCode and nuMixCoeffs (ETSI TS 102 114, C.6): 0 is silence, 1 to 16 are -60 to
//! -30 dB, 17 to 31 are -29 to -15 dB, 32 to 61 are -14.5 to 0 dB; there are no more
inline float MixScale(uint32_t code)
{
  if (code == 0)
    return 0.0f;
  const float n{static_cast<float>(std::min<uint32_t>(code, 61))};
  return FromDb(code <= 16 ? 2.0f * n - 62.0f : code <= 31 ? n - 46.0f : 0.5f * n - 30.5f);
}

//! The speakers of a mask of table 7-10, in the order that the numbers for them come in
inline std::vector<Speaker> SpeakersOf(uint32_t mask)
{
  constexpr uint32_t PAIRS{0xAE66};
  std::vector<Speaker> speakers;
  uint8_t speaker{0};
  for (unsigned int bit = 0; bit < 16; ++bit)
  {
    const uint8_t next{static_cast<uint8_t>(speaker + (PAIRS >> bit & 1) + 1)};
    for (; speaker < next; ++speaker)
    {
      if (mask >> bit & 1)
        speakers.push_back(static_cast<Speaker>(speaker));
    }
  }
  return speakers;
}
} // namespace DETAIL

/*!
 * \brief What a frame of E-AC-3 says of the mix (ETSI TS 102 366, annex E: the mixing metadata), or
 *        nothing where it is not such a frame. One that says nothing leaves both as they are.
 */
inline std::optional<Levels> ReadEac3(std::span<const uint8_t> frame)
{
  DETAIL::CBits b{frame};
  if (b.Get(16) != 0x0B77)
    return std::nullopt;
  if (b.Get(2) != 0 || b.Get(3) != 0) // the independent stream, the first one
    return std::nullopt;
  b.Skip(11);
  b.Skip(2 + 2); // the rate, and the blocks or the half rate
  const uint32_t mode{b.Get(3)}; // 0: two monos, 1: mono, 2: stereo, ...
  const bool lfe{b.Flag()};
  if (b.Get(5) <= 10)
    return std::nullopt;
  const int programs{mode == 0 ? 2 : 1};
  for (int n = 0; n < programs; ++n)
  {
    b.Skip(5);
    if (b.Flag())
      b.Skip(8);
  }

  Levels levels;
  LevelSet set;
  for (const Speaker speaker : {LEFT, CENTRE, RIGHT, LEFT_SURROUND, RIGHT_SURROUND, LFE})
  {
    set.speakers |= 1u << speaker;
    set.film[speaker] = 1.0f;
  }
  if (!b.Flag())
    return b.Ok() ? std::optional(levels) : std::nullopt;
  if (mode > 2)
    b.Skip(2);
  if (mode > 2 && (mode & 1))
    b.Skip(6);
  if (mode & 4)
    b.Skip(6);
  if (lfe && b.Flag())
    b.Skip(5);
  for (int n = 0; n < programs; ++n)
  {
    if (b.Flag())
    {
      const float scale{DETAIL::Scale(b.Get(6))};
      if (n == 0)
        levels.commentary = scale;
    }
  }
  if (b.Flag())
    set.film.fill(DETAIL::Scale(b.Get(6)));
  switch (b.Get(2))
  {
    case 1:
      b.Skip(5);
      break;
    case 2:
      b.Skip(12);
      break;
    case 3:
    {
      // (whether the 5 bits of the length are among those that it counts can be read both ways in
      // E.1.2.2 and E.1.3.1.22: they are not, as FFmpeg has it)
      const size_t bits{(b.Get(5) + 2) * 8};
      DETAIL::CBits more{b};
      if (more.Flag())
      {
        more.Skip(5);
        for (const Speaker speaker : {LEFT, CENTRE, RIGHT, LEFT_SURROUND, RIGHT_SURROUND, LFE})
        {
          if (more.Flag())
            set.film[speaker] *= DETAIL::ChannelScale(more.Get(4));
        }
      }
      b.Skip(bits);
      break;
    }
    default:
      break;
  }
  if (mode < 2 && b.Flag())
    levels.angle = static_cast<float>(std::min<uint32_t>(b.Get(8), 239)) * 1.5f;
  levels.sets.push_back(set);
  return b.Ok() ? std::optional(levels) : std::nullopt;
}

/*!
 * \brief What a frame of DTS Express says of the mix (ETSI TS 102 114, 7.5.3: the mixing metadata
 * of
 *        an audio asset descriptor), or nothing where it says nothing: what was said before holds
 *
 * bExternalMixFlag says who asks for these numbers, a mixer outside of the decoder or the one in
 * it, and changes none of them. The compression of the dynamic range before the mix
 * (nuControlMixerDRC) is the one that the listener asks for, up to a limit: here no one asks for
 * it. Only 3, with a gain of its own for both (nuCustomDRCCode), does not depend on that, and is
 * applied.
 */
inline std::optional<Levels> ReadDts(std::span<const uint8_t> frame)
{
  DETAIL::CBits b{frame};
  if (b.Get(32) != 0x64582025)
    return std::nullopt;
  b.Skip(8);
  const uint32_t index{b.Get(2)};
  const unsigned int wide{b.Flag() ? 4u : 0u};
  b.Skip(8 + wide);
  b.Skip(16 + wide);
  if (!b.Flag())
    return std::nullopt; // (whether there is mixing metadata is among the fixed fields)
  b.Skip(2 + 3);
  if (b.Flag())
    b.Skip(36);
  // (one presentation of one asset, as FFmpeg's decoder takes)
  if (b.Get(3) != 0 || b.Get(3) != 0)
    return std::nullopt;
  for (uint32_t mask = b.Get(index + 1); mask != 0; mask &= mask - 1)
    b.Skip(8);
  if (!b.Flag())
    return std::nullopt;
  b.Skip(2);
  const unsigned int maskBits{(b.Get(2) + 1) << 2};
  std::vector<std::vector<Speaker>> outputs(b.Get(2) + 1);
  for (std::vector<Speaker>& speakers : outputs)
    speakers = DETAIL::SpeakersOf(b.Get(maskBits));
  b.Skip(16 + wide);

  // the descriptor of the asset
  b.Skip(9 + 3);
  if (b.Flag())
    b.Skip(4);
  if (b.Flag())
    b.Skip(24);
  if (b.Flag())
    b.Skip((b.Get(10) + 1) * 8);
  b.Skip(5 + 4);
  const uint32_t total{b.Get(8) + 1};
  std::vector<Speaker> own; // where each of its channels is
  bool stereo{false}; // with a mix of two within
  const bool feeds{b.Flag()};
  if (feeds)
  {
    stereo = total > 2 && b.Flag();
    if (total > 6)
      b.Skip(1);
    const unsigned int speakerBits{b.Flag() ? (b.Get(2) + 1) << 2 : 0u};
    own = DETAIL::SpeakersOf(b.Get(speakerBits));
    std::vector<size_t> remapped(b.Get(3));
    for (size_t& speakers : remapped)
      speakers = DETAIL::SpeakersOf(b.Get(speakerBits)).size();
    for (const size_t speakers : remapped)
    {
      const uint32_t decoded{b.Get(5) + 1};
      for (size_t n = 0; n < speakers; ++n)
        b.Skip(5 * static_cast<size_t>(std::popcount(b.Get(decoded))));
    }
  }
  else
    b.Skip(3);
  if (own.size() != total)
    own = total == 1 ? std::vector{CENTRE} : std::vector{LEFT, RIGHT};
  const bool range{b.Flag()};
  if (range)
    b.Skip(8);
  if (b.Flag())
    b.Skip(5);
  if (range && stereo)
    b.Skip(8);

  Levels levels;
  levels.placed = total <= 2 ? total : 0;
  levels.sets.resize(outputs.size());
  float all{1.0f}; // of the film and the commentary, once mixed
  // a number for each speaker of each set, or one for all of them
  const auto readScales{[&]
                        {
                          const bool each{b.Flag()};
                          for (size_t s = 0; s < outputs.size(); ++s)
                          {
                            float scale{each ? 0.0f : DETAIL::MixScale(b.Get(6))};
                            for (const Speaker speaker : outputs[s])
                            {
                              if (each)
                                scale = DETAIL::MixScale(b.Get(6));
                              levels.sets[s].speakers |= 1u << speaker;
                              levels.sets[s].film[speaker] = scale;
                            }
                          }
                        }};
  if (b.Flag())
  {
    b.Skip(1);
    // C.5: 0 to 60 are -15 to 15 dB
    if (const uint32_t code{b.Get(6)}; code <= 60)
      all = FromDb(0.5f * static_cast<float>(code) - 15.0f);
    if (b.Get(2) == 3)
    {
      const uint32_t code{b.Get(8)};
      if (range)
        all *= FromDb(0.25f * static_cast<float>(code + 1) - 32.0f);
    }
    else
      b.Skip(3);
    readScales();
    // where each channel goes and how loud, of each set (one of more than two is heard as two, which
    // is not what these are for, and nothing that is needed comes after them)
    for (size_t s = 0; levels.placed != 0 && s < outputs.size(); ++s)
    {
      for (uint32_t channel = 0; channel < levels.placed; ++channel)
      {
        const uint32_t mask{b.Get(static_cast<unsigned int>(outputs[s].size()))};
        for (size_t n = 0; n < outputs[s].size(); ++n)
        {
          if (mask >> n & 1)
            levels.sets[s].commentary[channel][outputs[s][n]] = DETAIL::MixScale(b.Get(6));
        }
      }
    }
  }
  else
  {
    // no metadata, or the short one (bOnetoOneMixingFlag): each channel goes to its own speaker,
    // and there is a scale for the film, or for the commentary where bDecodeAssetInSecondaryDecoder
    // is not set. It comes after the sizes of what the asset is made of
    if (!feeds || b.Get(2) != 2) // (2: DTS Express)
      return std::nullopt;
    b.Skip(14);
    if (b.Flag())
      b.Skip(2);
    if (!b.Flag())
      return std::nullopt;
    readScales();
    const bool ofFilm{b.Flag()};
    for (LevelSet& set : levels.sets)
    {
      for (uint32_t channel = 0; channel < levels.placed; ++channel)
      {
        const Speaker speaker{own[channel]};
        set.commentary[channel][speaker] = ofFilm || !set.Has(speaker) ? 1.0f : set.film[speaker];
      }
      if (!ofFilm)
        set.film.fill(1.0f);
    }
  }
  std::erase_if(levels.sets, [](const LevelSet& set) { return set.speakers == 0; });
  levels.commentary = all;
  for (LevelSet& set : levels.sets)
  {
    for (float& gain : set.film)
      gain *= all;
  }
  return b.Ok() ? std::optional(levels) : std::nullopt;
}

//! What is heard of a channel of the film, and of each channel of the commentary in it
struct Gains
{
  float film{1.0f};
  std::array<float, 2> commentary{};
};

namespace DETAIL
{
struct Seat
{
  AEChannel channel;
  Speaker speaker;
};
//! Which channel of the film each speaker is, the best one first: for the channel and for the
//! speaker
inline constexpr std::array SEATS{
    Seat{AE_CH_FL, LEFT},
    Seat{AE_CH_FR, RIGHT},
    Seat{AE_CH_FC, CENTRE},
    Seat{AE_CH_LFE, LFE},
    Seat{AE_CH_LFE, LFE2},
    Seat{AE_CH_BC, CENTRE_SURROUND},
    Seat{AE_CH_SL, LEFT_SIDE},
    Seat{AE_CH_SR, RIGHT_SIDE},
    Seat{AE_CH_BL, LEFT_REAR},
    Seat{AE_CH_BR, RIGHT_REAR},
    Seat{AE_CH_SL, LEFT_SURROUND},
    Seat{AE_CH_SR, RIGHT_SURROUND},
    Seat{AE_CH_BL, LEFT_SURROUND},
    Seat{AE_CH_BR, RIGHT_SURROUND},
    Seat{AE_CH_SL, LEFT_REAR},
    Seat{AE_CH_SR, RIGHT_REAR},
    Seat{AE_CH_BL, LEFT_SIDE},
    Seat{AE_CH_BR, RIGHT_SIDE},
    Seat{AE_CH_FLOC, LEFT_OF_CENTRE},
    Seat{AE_CH_FROC, RIGHT_OF_CENTRE},
    Seat{AE_CH_FLOC, LEFT},
    Seat{AE_CH_FROC, RIGHT},
    Seat{AE_CH_TFL, LEFT_HEIGHT},
    Seat{AE_CH_TFR, RIGHT_HEIGHT},
    Seat{AE_CH_TFC, CENTRE_HEIGHT},
    Seat{AE_CH_TC, OVER_HEAD},
    Seat{AE_CH_TBL, LEFT_HEIGHT_REAR},
    Seat{AE_CH_TBR, RIGHT_HEIGHT_REAR},
    Seat{AE_CH_TBC, CENTRE_HEIGHT_REAR},
};

//! Where a speaker that the film does not have is, in degrees clockwise from the centre
inline constexpr std::array<float, SPEAKERS> ANGLES{
    0.0f,   330.0f, 30.0f,  250.5f, 109.5f, 0.0f,   180.0f, 330.0f, 30.0f,
    210.0f, 150.0f, 0.0f,   0.0f,   345.0f, 15.0f,  300.0f, 60.0f,  270.0f,
    90.0f,  0.0f,   270.0f, 90.0f,  180.0f, 210.0f, 150.0f};

/*!
 * The angles of the channels of a film. Those of 5.1 are where tables E.2.14 and E.2.15 of ETSI TS
 * 102 366 have them; one of 7.1 keeps them for the speakers of the sides, so that what a disc puts
 * at the right surround comes from one speaker.
 */
inline std::optional<float> AngleOf(AEChannel channel)
{
  switch (channel)
  {
    case AE_CH_FC:
      return 0.0f;
    case AE_CH_FR:
      return 30.0f;
    case AE_CH_SR:
      return 109.5f;
    case AE_CH_BR:
      return 150.0f;
    case AE_CH_BC:
      return 180.0f;
    case AE_CH_BL:
      return 210.0f;
    case AE_CH_SL:
      return 250.5f;
    case AE_CH_FL:
      return 330.0f;
    default:
      return std::nullopt;
  }
}

/*!
 * \brief Puts a channel of the commentary at an angle: in the two channels of the film around it,
 *        with the same power in all (ETSI TS 102 366, E.2.10.9: for 5.1 these are tables E.2.14 and
 *        E.2.15)
 *
 * A film with nothing behind the listener has all of what is from one of its front speakers to
 * where that side ends behind in that speaker, and what is behind goes from one to the other: table
 * E.2.13.
 */
inline void PutAt(std::span<const AEChannel> film,
                  float angle,
                  float gain,
                  unsigned int side,
                  std::span<Gains> gains)
{
  struct Point
  {
    float angle;
    size_t channel;
  };
  std::vector<Point> points;
  bool behind{false};
  for (size_t c = 0; c < film.size(); ++c)
  {
    if (const std::optional<float> at{AngleOf(film[c])})
    {
      points.push_back({*at, c});
      behind |= *at > 30.0f && *at < 330.0f;
    }
  }
  if (points.empty())
  {
    if (film.size() == 1)
      gains[0].commentary[side] += gain;
    return;
  }
  for (size_t n = points.size(); !behind && n-- > 0;)
  {
    if (points[n].angle != 0.0f)
      points.push_back({points[n].angle == 30.0f ? 150.0f : 210.0f, points[n].channel});
  }
  std::ranges::sort(points, {}, &Point::angle);
  const auto next{std::ranges::upper_bound(points, angle, {}, &Point::angle)};
  const Point& after{next == points.end() ? points.front() : *next};
  const Point& before{next == points.begin() ? points.back() : *(next - 1)};
  if (before.channel == after.channel)
  {
    gains[before.channel].commentary[side] += gain;
    return;
  }
  const auto clockwise{[&](float to) { return std::fmod(to - before.angle + 360.0f, 360.0f); }};
  constexpr float QUARTER{1.57079633f};
  const float part{clockwise(angle) / clockwise(after.angle) * QUARTER};
  gains[before.channel].commentary[side] += gain * std::cos(part);
  gains[after.channel].commentary[side] += gain * std::sin(part);
}

//! Puts a channel of the commentary in a speaker: in the film's channel that is there, or at the
//! angle where it would be
inline void PutIn(std::span<const AEChannel> film,
                  Speaker speaker,
                  float gain,
                  unsigned int side,
                  std::span<Gains> gains)
{
  for (const Seat& seat : SEATS)
  {
    if (const auto at{std::ranges::find(film, seat.channel)};
        seat.speaker == speaker && at != film.end())
    {
      gains[static_cast<size_t>(at - film.begin())].commentary[side] += gain;
      return;
    }
  }
  constexpr float HALF_POWER{0.70710678f};
  if (speaker == LFE || speaker == LFE2)
    return; // (nothing of a voice)
  if (film.size() == 1)
    gain *= HALF_POWER; // (the left and the right in one)
  PutAt(film, ANGLES[speaker], gain, side, gains);
}

//! Which speaker of a set is this channel of the film
inline std::optional<Speaker> SpeakerIn(const LevelSet& set, AEChannel channel)
{
  for (const Seat& seat : SEATS)
  {
    if (seat.channel == channel && set.Has(seat.speaker))
      return seat.speaker;
  }
  return std::nullopt;
}

//! How loud a channel of the film is with a set
inline float FilmLevel(const LevelSet& set, AEChannel channel)
{
  if (const std::optional<Speaker> speaker{SpeakerIn(set, channel)})
    return set.film[*speaker];
  // it has no number of its own (a height, most often): as the loudest of those that it is near
  const auto loudest{[&](std::initializer_list<Speaker> speakers)
                     {
                       std::optional<float> level;
                       for (const Speaker speaker : speakers)
                       {
                         if (set.Has(speaker))
                           level = std::max(level.value_or(0.0f), set.film[speaker]);
                       }
                       return level;
                     }};
  if (const auto level{loudest({LEFT_SURROUND, RIGHT_SURROUND})}; level && channel == AE_CH_BC)
    return *level;
  if (const auto level{loudest({LEFT, RIGHT})})
    return *level;
  return loudest({CENTRE}).value_or(1.0f);
}

/*!
 * \brief The numbers for this film
 *
 * A disc may have some for each number of speakers that the film can be played with
 * (nuNumMixOutConfigs), the smallest one first most often. The film is played with all of its own
 * here, so the set with a number for most of them is the one for it; and of those the one with the
 * fewest for speakers that the film does not have.
 */
inline const LevelSet* SetFor(const std::vector<LevelSet>& sets, std::span<const AEChannel> film)
{
  const LevelSet* best{nullptr};
  std::pair<int, int> most{};
  for (const LevelSet& set : sets)
  {
    uint32_t used{0};
    for (const AEChannel channel : film)
    {
      if (const std::optional<Speaker> speaker{SpeakerIn(set, channel)})
        used |= 1u << *speaker;
    }
    const std::pair fits{std::popcount(used), -std::popcount(set.speakers & ~used)};
    if (!best || fits > most)
    {
      best = &set;
      most = fits;
    }
  }
  return best;
}
} // namespace DETAIL

/*!
 * \brief What each channel of a film gets of the film and of its commentary
 * \param layout what each channel of the film is
 * \param sides one or two channels of commentary
 */
inline std::vector<Gains> Route(const Levels& levels,
                                std::span<const AEChannel> layout,
                                unsigned int sides)
{
  std::vector<AEChannel> film{layout.begin(), layout.end()};
  // (the two of a film of 5.1 are the same speakers, whichever its decoder calls them)
  if (std::ranges::find(film, AE_CH_SL) == film.end() &&
      std::ranges::find(film, AE_CH_SR) == film.end())
  {
    std::ranges::replace(film, AE_CH_BL, AE_CH_SL);
    std::ranges::replace(film, AE_CH_BR, AE_CH_SR);
  }
  std::vector<Gains> gains(film.size());
  const LevelSet* set{DETAIL::SetFor(levels.sets, film)};
  for (size_t c = 0; set && c < film.size(); ++c)
    gains[c].film = DETAIL::FilmLevel(*set, film[c]);
  for (unsigned int side = 0; side < std::min(sides, 2u); ++side)
  {
    if (set && levels.placed == sides)
    {
      for (uint8_t n = 0; n < SPEAKERS; ++n)
      {
        if (const float gain{set->commentary[side][n]}; gain > 0.0f)
          DETAIL::PutIn(film, static_cast<Speaker>(n), gain * levels.commentary, side, gains);
      }
    }
    else if (sides == 1)
      DETAIL::PutAt(film, levels.angle, levels.commentary, side, gains);
    else
      DETAIL::PutIn(film, side == 0 ? LEFT : RIGHT, levels.commentary, side, gains);
  }
  return gains;
}

/*!
 * \brief Adds a commentary to the film: the samples of a frame, in place, in the scale of -1 to 1
 *
 * What each channel gets of the film and of each channel of the commentary goes from what it was to
 * what it is to be in RAMP, whether a level changes or the place of the commentary. Where the sum
 * would go beyond the scale, all its channels are lowered together and come back in RELEASE, so
 * that the place of each sound does not move. They begin to go down ATTACK before, as far as the
 * frame has that much before it (one of TrueHD has 40 samples): with less, no faster than each
 * sample needs to stay within.
 */
class CMixer
{
public:
  static constexpr float RAMP{0.05f};
  static constexpr float ATTACK{0.002f};
  static constexpr float RELEASE{0.25f};

  //! The next frame does not follow the one before: its levels are taken at once
  void Jump() { m_jump = true; }

  //! Whether a frame with no commentary comes out as it is
  bool Idle() const
  {
    return m_limit == 1.0f &&
           std::ranges::all_of(m_now, [](const Gains& now) { return now.film == 1.0f; });
  }
  //! Whether the commentary that is given is silent
  bool Silent() const
  {
    return std::ranges::all_of(m_now, [](const Gains& now)
                               { return now.commentary == std::array{0.0f, 0.0f}; });
  }

  /*!
   * \param film the samples of each channel
   * \param gains what each channel is to get, of Route()
   * \param commentary its samples, interleaved, as many as those of the film; empty: there is none
   * \param sides one or two channels of commentary
   */
  void Run(std::span<std::vector<double>> film,
           std::span<const Gains> gains,
           size_t frames,
           std::span<const float> commentary,
           unsigned int sides,
           int rate)
  {
    const size_t channels{std::min(film.size(), gains.size())};
    // (the channels of the film are others: nothing to go from)
    const bool jump{std::exchange(m_jump, false) || (!m_now.empty() && m_now.size() != channels)};
    m_now.resize(channels);
    const bool voice{!commentary.empty()};
    // (one that begins does so at its level)
    const bool begins{jump || m_sides != sides};

    const float step{1.0f / (RAMP * static_cast<float>(rate))};
    m_peak.assign(frames, 0.0f);
    for (size_t c = 0; c < channels; ++c)
    {
      const float target{voice ? gains[c].film : 1.0f};
      Gains now{m_now[c]};
      if (jump)
        now.film = target;
      if (begins)
        now.commentary = gains[c].commentary;
      for (size_t n = 0; n < frames; ++n)
      {
        now.film = Towards(now.film, target, step);
        double sum{film[c][n] * static_cast<double>(now.film)};
        for (unsigned int side = 0; voice && side < sides; ++side)
        {
          float& gain{now.commentary[side]};
          gain = Towards(gain, gains[c].commentary[side], step);
          sum += static_cast<double>(commentary[n * sides + side] * gain);
        }
        film[c][n] = sum;
        m_peak[n] = std::max(m_peak[n], static_cast<float>(std::abs(sum)));
      }
      m_now[c] = now;
    }
    m_sides = voice ? sides : 0;
    Limit(film.first(channels), frames, rate);
  }

  uint64_t Limited() const { return m_limited; } //!< samples lowered

private:
  static float Towards(float from, float to, float step)
  {
    return from < to ? std::min(from + step, to) : std::max(from - step, to);
  }

  void Limit(std::span<std::vector<double>> film, size_t frames, int rate)
  {
    const float attack{1.0f / (ATTACK * static_cast<float>(rate))};
    const float release{1.0f / (RELEASE * static_cast<float>(rate))};
    if (m_limit == 1.0f && std::ranges::none_of(m_peak, [](float peak) { return peak > 1.0f; }))
      return;
    m_ahead.resize(frames);
    float ahead{1.0f};
    for (size_t n = frames; n-- > 0;)
    {
      m_peak[n] =
          m_peak[n] > 1.0f ? 1.0f / m_peak[n] : 1.0f; // now the most it may be multiplied by
      ahead = std::min(ahead + attack, m_peak[n]);
      m_ahead[n] = ahead;
    }
    for (size_t n = 0; n < frames; ++n)
    {
      m_limit = std::min({m_limit + release, std::max(m_ahead[n], m_limit - attack), m_peak[n]});
      if (m_limit < 1.0f)
      {
        for (std::vector<double>& channel : film)
          channel[n] *= static_cast<double>(m_limit);
        ++m_limited;
      }
    }
  }

  std::vector<Gains> m_now; //!< of each channel
  unsigned int m_sides{0}; //!< of the commentary in the last frame; 0: there was none
  float m_limit{1.0f};
  bool m_jump{false};
  std::vector<float> m_peak;
  std::vector<float> m_ahead;
  uint64_t m_limited{0};
};
} // namespace KODI::DISCPIP
