/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AESpeakers.h"

#include "AEPeqProcessor.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <numbers>
#include <utility>

namespace AE::SPEAKERS
{
namespace
{
constexpr std::pair<AEChannel, std::string_view> NAMES[]{
    {AE_CH_FL, "FL"}, {AE_CH_FR, "FR"},     {AE_CH_FC, "FC"},    {AE_CH_LFE, "LFE"},
    {AE_CH_BL, "BL"}, {AE_CH_BR, "BR"},     {AE_CH_BC, "BC"},    {AE_CH_SL, "SL"},
    {AE_CH_SR, "SR"}, {AE_CH_FLOC, "FLOC"}, {AE_CH_FROC, "FROC"}};
constexpr std::string_view GROUPS[]{"front", "centre", "side", "back"};
// The channel of the subwoofer is played this much louder than the others.
constexpr double SUBWOOFER_DB = 10;
// Two channels with the same bass, at full level, still fit in it.
constexpr double ROOM_DB = 6;
constexpr double SETTLE_SECONDS = 0.1;
constexpr size_t PART = 1024;

PEQ::Biquad Half(double frequency, unsigned int rate, bool high)
{
  // From the Audio EQ Cookbook by Robert Bristow-Johnson, with the Q of Butterworth.
  const double angle = 2 * std::numbers::pi * frequency / rate;
  const double alpha = std::sin(angle) / std::numbers::sqrt2;
  const double cosine = std::cos(angle);
  const double scale = 1 / (1 + alpha);
  const double side = (high ? 1 + cosine : 1 - cosine) / 2 * scale;
  return {side, high ? -2 * side : 2 * side, side, -2 * cosine * scale, (1 - alpha) * scale};
}

// The time between a speaker and the farthest one, in frames.
size_t Wait(double metres, double farthest, unsigned int rate)
{
  return static_cast<size_t>(std::lround((farthest - metres) / METRES_PER_SECOND * rate));
}
} // namespace

std::optional<Group> GroupOf(AEChannel speaker)
{
  switch (speaker)
  {
    case AE_CH_FL:
    case AE_CH_FR:
    case AE_CH_FLOC:
    case AE_CH_FROC:
      return Group::FRONT;
    case AE_CH_FC:
      return Group::CENTRE;
    case AE_CH_SL:
    case AE_CH_SR:
      return Group::SIDE;
    case AE_CH_BL:
    case AE_CH_BR:
    case AE_CH_BC:
      return Group::BACK;
    default:
      return {};
  }
}

std::string_view NameOf(AEChannel speaker)
{
  for (const auto& [known, name] : NAMES)
    if (known == speaker)
      return name;
  return {};
}

SpeakerSet::Speaker SpeakerSet::Of(AEChannel speaker) const
{
  const auto found = speakers.find(speaker);
  return found == speakers.end() ? Speaker{} : found->second;
}

void SpeakerSet::Put(AEChannel speaker, const Speaker& how)
{
  if (how == Speaker{})
    speakers.erase(speaker);
  else
    speakers[speaker] = how;
}

bool SpeakerSet::MovesBass() const
{
  return std::any_of(cuts.begin(), cuts.end(), [](unsigned int cut) { return cut != 0; });
}

double SpeakerSet::LoweredDb() const
{
  double loudest = 0;
  for (const auto& [speaker, how] : speakers)
    loudest = std::max(loudest, how.db);
  return loudest + (MovesBass() && !louder ? ROOM_DB : 0);
}

bool SpeakerSet::ChangesSound() const
{
  return !speakers.empty() || MovesBass();
}

Bass::Bass(const SpeakerSet& setup, std::span<const AEChannel> speakers, unsigned int sampleRate)
  : m_count(speakers.size()),
    m_level(setup.louder ? std::pow(10., -SUBWOOFER_DB / 20) : 1)
{
  const auto subwoofer = std::find(speakers.begin(), speakers.end(), AE_CH_LFE);
  // Without one, each speaker keeps its bass.
  if (subwoofer == speakers.end())
    return;
  m_subwoofer = subwoofer - speakers.begin();
  std::vector<unsigned int> cuts;
  for (size_t i = 0; i < speakers.size(); ++i)
  {
    const auto group = GroupOf(speakers[i]);
    const unsigned int cut = group ? setup.cuts[static_cast<size_t>(*group)] : 0;
    if (cut == 0)
      continue;
    const size_t place = std::find(cuts.begin(), cuts.end(), cut) - cuts.begin();
    if (place == cuts.size())
    {
      cuts.push_back(cut);
      m_low.push_back({Half(cut, sampleRate, false)});
    }
    m_speakers.push_back({i, place, {Half(cut, sampleRate, true)}});
  }
  m_sums.resize(cuts.size());
}

double Bass::Filter::Next(double value)
{
  for (auto& state : states)
  {
    const double out = section.b0 * value + state[0];
    state[0] = section.b1 * value + state[1] - section.a1 * out;
    state[1] = section.b2 * value - section.a2 * out;
    value = out;
  }
  return value;
}

void Bass::Filter::Settle()
{
  // What is left of a sound that ended long ago would only make the filter slow.
  for (auto& state : states)
    if (std::abs(state[0]) < 1.e-60 && std::abs(state[1]) < 1.e-60)
      state[0] = state[1] = 0;
}

void Bass::Process(std::span<float* const> planes, size_t frames)
{
  if (Neutral())
    return;
  const size_t stride = planes.size() == 1 ? m_count : 1;
  const auto sample = [&](size_t speaker, size_t n) -> float&
  { return planes.size() == 1 ? planes[0][n * stride + speaker] : planes[speaker][n]; };
  for (size_t n = 0; n < frames; ++n)
  {
    std::fill(m_sums.begin(), m_sums.end(), 0.);
    for (auto& speaker : m_speakers)
    {
      float& place = sample(speaker.place, n);
      // One damaged sample must not stay in the filters.
      const double value = std::isfinite(place) ? static_cast<double>(place) : 0;
      m_sums[speaker.cut] += value;
      place = static_cast<float>(speaker.high.Next(value));
    }
    double bass = 0;
    for (size_t i = 0; i < m_low.size(); ++i)
      bass += m_low[i].Next(m_sums[i]);
    float& subwoofer = sample(m_subwoofer, n);
    subwoofer = static_cast<float>(static_cast<double>(subwoofer) + m_level * bass);
  }
  for (auto& speaker : m_speakers)
    speaker.high.Settle();
  for (auto& low : m_low)
    low.Settle();
}

void Bass::Discontinuity()
{
  const auto clear = [](Filter& filter)
  {
    for (auto& state : filter.states)
      state[0] = state[1] = 0;
  };
  for (auto& speaker : m_speakers)
    clear(speaker.high);
  for (auto& low : m_low)
    clear(low);
}

Processor::Processor(const SpeakerSet& setup,
                     std::span<const AEChannel> speakers,
                     unsigned int sampleRate)
  : m_bass(std::make_unique<Bass>(setup, speakers, sampleRate)),
    m_count(speakers.size()),
    m_settle(static_cast<size_t>(SETTLE_SECONDS * sampleRate)),
    m_fade(static_cast<size_t>(PEQ::FADE_SECONDS * sampleRate))
{
  double farthest = 0;
  for (const auto speaker : speakers)
    farthest = std::max(farthest, setup.Of(speaker).metres);
  // The same for every output of this place, whatever speakers it opens with.
  const double lowered = setup.LoweredDb();
  ROOM::Plan plan;
  for (const auto speaker : speakers)
  {
    const auto how = setup.Of(speaker);
    const size_t wait = Wait(how.metres, farthest, sampleRate);
    const double db = how.db - lowered;
    plan.speakers.push_back({wait, db == 0 ? 1.f : static_cast<float>(std::pow(10., db / 20))});
    plan.length = std::max(plan.length, wait + 1);
  }
  m_neutral = m_bass->Neutral() && plan.Neutral();
  m_trim = std::make_unique<ROOM::Processor>(std::move(plan), sampleRate);
  m_samples.resize(m_count * PART);
}

std::unique_ptr<Processor> Processor::Follow(std::unique_ptr<Processor> previous, bool fade)
{
  auto trim = m_trim->Follow(previous ? std::move(previous->m_trim) : nullptr, fade);
  if (previous)
    previous->m_trim = std::move(trim);
  const bool last = previous && !previous->m_bass->Neutral();
  if (fade && (last || !m_bass->Neutral()))
  {
    if (last)
      m_last = std::move(previous->m_bass);
    m_left = m_settle + m_fade;
  }
  return previous;
}

void Processor::MoveBass(std::span<float* const> planes, size_t frames)
{
  const size_t stride = planes.size() == 1 ? m_count : 1;
  std::array<float*, AE_CH_MAX> now;
  std::array<float*, AE_CH_MAX> next;
  size_t done = 0;
  const auto rest = [&]
  {
    for (size_t i = 0; i < planes.size(); ++i)
      now[i] = planes[i] + done * stride;
    return std::span<float* const>(now.data(), planes.size());
  };
  // The new one plays a copy, unheard until its low filters are as they should.
  while (m_left > 0 && done < frames)
  {
    const size_t part = std::min({frames - done, m_left, PART});
    const auto last = rest();
    for (size_t i = 0; i < m_count; ++i)
    {
      next[i] = &m_samples[i * PART];
      const float* from = planes.size() == 1 ? now[0] + i : now[i];
      for (size_t n = 0; n < part; ++n)
        next[i][n] = from[n * stride];
    }
    if (m_last)
      m_last->Process(last, part);
    m_bass->Process({next.data(), m_count}, part);
    for (size_t i = 0; i < m_count; ++i)
    {
      float* sample = planes.size() == 1 ? now[0] + i : now[i];
      for (size_t n = m_left > m_fade ? m_left - m_fade : 0; n < part; ++n)
      {
        const float t = 1 - static_cast<float>(m_left - n) / static_cast<float>(m_fade);
        float& value = sample[n * stride];
        value += t * t * (3 - 2 * t) * (next[i][n] - value);
      }
    }
    m_left -= part;
    done += part;
  }
  if (done < frames)
    m_bass->Process(rest(), frames - done);
}

void Processor::Discontinuity()
{
  m_left = 0;
  m_bass->Discontinuity();
  m_trim->Discontinuity();
}

std::unique_ptr<Processor> Trimmed::Make(const SpeakerSet* setup, const SOUND::Output& output)
{
  return std::make_unique<Processor>(setup ? *setup : SpeakerSet{}, output.speakers,
                                     output.sampleRate);
}

namespace
{
std::string Text(double value)
{
  char text[32];
  const auto [end, error] = std::to_chars(text, text + sizeof(text), value);
  return {text, end};
}

std::string_view Word(std::string_view& text)
{
  const auto word = text.substr(0, text.find(' '));
  text.remove_prefix(std::min(text.size(), word.size() + 1));
  return word;
}
} // namespace

// "level FL -2.5", "metres FL 3.1", "small front 80" and "subwoofer 0", one in each line.
std::string Trimmed::Write(const Choice& choice)
{
  const SpeakerSet& setup = *choice.filters;
  std::string text = choice.on ? " on\n" : " off\n";
  for (const auto& [speaker, how] : setup.speakers)
  {
    const std::string name(NameOf(speaker));
    text +=
        "level " + name + ' ' + Text(how.db) + "\nmetres " + name + ' ' + Text(how.metres) + '\n';
  }
  for (size_t i = 0; i < setup.cuts.size(); ++i)
    if (setup.cuts[i])
      text += "small " + std::string(GROUPS[i]) + ' ' + std::to_string(setup.cuts[i]) + '\n';
  if (!setup.louder)
    text += "subwoofer 0\n";
  return text;
}

std::optional<Choice> Trimmed::Parse(std::string file)
{
  std::string_view text = file;
  const bool on = text.starts_with(" on\n");
  if (!on && !text.starts_with(" off\n"))
    return {};
  text.remove_prefix(on ? 4 : 5);
  SpeakerSet setup;
  while (!text.empty())
  {
    auto line = text.substr(0, text.find('\n'));
    if (line.size() == text.size())
      return {};
    text.remove_prefix(line.size() + 1);
    const auto what = Word(line);
    const auto which = what == "subwoofer" ? std::string_view() : Word(line);
    double value = 0;
    const auto [end, error] = std::from_chars(line.data(), line.data() + line.size(), value);
    if (error != std::errc() || end != line.data() + line.size() || !std::isfinite(value))
      return {};
    const auto speaker = std::find_if(std::begin(NAMES), std::end(NAMES),
                                      [&](const auto& name) { return name.second == which; });
    const auto group = std::find(std::begin(GROUPS), std::end(GROUPS), which);
    if (what == "level" && speaker != std::end(NAMES) && std::abs(value) <= MAX_DB)
      setup.speakers[speaker->first].db = value;
    else if (what == "metres" && speaker != std::end(NAMES) && value >= MIN_METRES &&
             value <= MAX_METRES)
      setup.speakers[speaker->first].metres = value;
    else if (what == "small" && group != std::end(GROUPS) && value >= MIN_CUT && value <= MAX_CUT)
      setup.cuts[group - std::begin(GROUPS)] = static_cast<unsigned int>(value);
    else if (what == "subwoofer" && value == 0)
      setup.louder = false;
    else
      return {};
  }
  return Choice{std::make_shared<const SpeakerSet>(std::move(setup)), on};
}
} // namespace AE::SPEAKERS

template class AE::SOUND::Control<AE::SPEAKERS::Trimmed>;
