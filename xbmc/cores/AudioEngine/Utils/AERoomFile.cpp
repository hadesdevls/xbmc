/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AERoomFile.h"

#include "AEPeqImport.h"
#include "AERoomDesign.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>
#include <utility>

namespace AE::ROOM
{
namespace
{
template<class T>
T Little(std::string_view bytes, size_t at)
{
  T value{};
  for (size_t i = 0; i < sizeof(T); ++i)
    value |= static_cast<T>(static_cast<unsigned char>(bytes[at + i])) << (8 * i);
  return value;
}

// What the files that a text names may take at once. A text of eight filters at 192 kHz takes 18 MB.
constexpr size_t MAX_HELD = 4 * MAX_BYTES;

// The speakers in the order in which WAV files number them. Those above the head and
// the ones that no output of Kodi has are missing.
constexpr std::pair<unsigned int, AEChannel> PLACES[]{
    {0, AE_CH_FL},   {1, AE_CH_FR},   {2, AE_CH_FC}, {3, AE_CH_LFE}, {4, AE_CH_BL}, {5, AE_CH_BR},
    {6, AE_CH_FLOC}, {7, AE_CH_FROC}, {8, AE_CH_BC}, {9, AE_CH_SL},  {10, AE_CH_SR}};

// Which speaker each channel is for. None: nobody can know.
std::vector<AEChannel> Speakers(size_t count, uint32_t mask)
{
  if (mask == 0)
    mask = count == 2 ? 0x3 : count == 6 ? 0x3f : count == 8 ? 0x63f : 0;
  std::vector<AEChannel> speakers;
  for (const auto& [bit, speaker] : PLACES)
    if (mask & (1U << bit))
    {
      speakers.push_back(speaker);
      mask &= ~(1U << bit);
    }
  if (mask != 0 || speakers.size() != count)
    return {};
  return speakers;
}

bool Silent(const std::vector<float>& filter)
{
  return std::all_of(filter.begin(), filter.end(), [](float value) { return value == 0; });
}

// The lines of a text, without what editors leave around them.
struct Lines
{
  std::string_view text;
  size_t number{0};
  std::optional<std::string_view> Next()
  {
    if (text.empty())
      return {};
    ++number;
    const auto end = text.find('\n');
    auto line = text.substr(0, end);
    text.remove_prefix(std::min(text.size(), line.size() + 1));
    const auto first = line.find_first_not_of(" \t\r");
    if (first == line.npos)
      return std::string_view{};
    return line.substr(first, line.find_last_not_of(" \t\r") + 1 - first);
  }
};

std::vector<std::string_view> Words(std::string_view line)
{
  std::vector<std::string_view> words;
  while (true)
  {
    line.remove_prefix(std::min(line.find_first_not_of(" \t"), line.size()));
    if (line.empty())
      return words;
    words.push_back(line.substr(0, line.find_first_of(" \t")));
    line.remove_prefix(words.back().size());
  }
}

template<class T>
bool Number(std::string_view word, T& value, int base = 10)
{
  const auto [end, error] = std::from_chars(word.data(), word.data() + word.size(), value, base);
  return error == std::errc() && end == word.data() + word.size();
}

bool Number(std::string_view word, double& value)
{
  const auto [end, error] =
      std::from_chars(word.data(), word.data() + word.size(), value, std::chars_format::fixed);
  return error == std::errc() && end == word.data() + word.size() && std::isfinite(value);
}

// What editors for Windows put before a text.
std::string_view WithoutMark(std::string_view text)
{
  return text.starts_with("\xef\xbb\xbf") ? text.substr(3) : text;
}

// The folder that a file had on the computer where it was made says nothing here.
std::string WithoutFolder(std::string_view name)
{
  return std::string(name.substr(name.find_last_of("/\\") + 1));
}

// "1.5": channel 1, half of it.
bool Share(std::string_view word, size_t channels, size_t& channel, double& level)
{
  const double sign = word.starts_with('-') ? -1 : 1;
  if (sign < 0)
    word.remove_prefix(1);
  const auto point = word.find('.');
  if (!Number(word.substr(0, point), channel) || channel >= channels)
    return false;
  level = 0;
  if (point != word.npos && word.size() > point + 1 &&
      !Number("0" + std::string(word.substr(point)), level))
    return false;
  // (the manual of Convolver asks for "-0.99999" there: its "-0.0" is as "0.0")
  if (sign < 0 && channel == 0 && level == 0)
    return false;
  level = sign * (level == 0 ? 1 : level);
  return true;
}
} // namespace

std::variant<Problem, Wave> ReadWave(std::string_view bytes)
{
  constexpr size_t HEAD = 12;
  constexpr size_t CHUNK = 8;
  if (bytes.size() < HEAD || bytes.substr(0, 4) != "RIFF" || bytes.substr(8, 4) != "WAVE")
    return Problem{Code::WAVE};
  std::string_view format;
  std::optional<std::string_view> data;
  for (size_t at = HEAD; at + CHUNK <= bytes.size() && !data;)
  {
    const auto name = bytes.substr(at, 4);
    const size_t size = Little<uint32_t>(bytes, at + 4);
    at += CHUNK;
    if (size > bytes.size() - at)
      return Problem{Code::DAMAGED};
    if (name == "fmt ")
      format = bytes.substr(at, size);
    else if (name == "data")
      data = bytes.substr(at, size);
    at += size + (size & 1);
  }
  if (format.size() < 16 || !data)
    return Problem{Code::WAVE};

  Wave wave;
  auto kind = Little<uint16_t>(format, 0);
  const size_t channels = Little<uint16_t>(format, 2);
  wave.sampleRate = Little<uint32_t>(format, 4);
  const size_t frame = Little<uint16_t>(format, 12);
  const size_t bits = Little<uint16_t>(format, 14);
  if (kind == 0xfffe && format.size() >= 40)
  {
    wave.mask = Little<uint32_t>(format, 20);
    // What the kind means is told by its first two bytes, if the rest is as always.
    kind = Little<uint16_t>(format, 24);
    if (format.substr(26, 14) != std::string_view("\0\0\0\0\x10\0\x80\0\0\xaa\0\x38\x9b\x71", 14))
      return Problem{Code::WAVE};
  }
  const bool real = kind == 3;
  if ((!real && kind != 1) ||
      (real ? bits != 32 && bits != 64 : bits != 16 && bits != 24 && bits != 32) || channels == 0 ||
      channels > AE_CH_MAX || frame != channels * bits / 8 || wave.sampleRate < MIN_RATE ||
      wave.sampleRate > MAX_RATE)
    return Problem{Code::WAVE};
  if (data->size() % frame != 0)
    return Problem{Code::DAMAGED};
  const size_t frames = data->size() / frame;
  if (frames == 0)
    return Problem{Code::SILENT};
  if (static_cast<double>(frames) > MAX_SECONDS * wave.sampleRate)
    return Problem{Code::TOO_LONG};

  wave.channels.assign(channels, std::vector<float>(frames));
  const size_t width = bits / 8;
  for (size_t n = 0; n < frames; ++n)
    for (size_t i = 0; i < channels; ++i)
    {
      const size_t at = n * frame + i * width;
      double value;
      if (real)
        value = width == 4 ? static_cast<double>(std::bit_cast<float>(Little<uint32_t>(*data, at)))
                           : std::bit_cast<double>(Little<uint64_t>(*data, at));
      else
      {
        uint32_t sample = 0;
        for (size_t byte = 0; byte < width; ++byte)
          sample |= static_cast<uint32_t>(static_cast<unsigned char>((*data)[at + byte]))
                    << (32 - bits + 8 * byte);
        value = static_cast<int32_t>(sample) / 2147483648.;
      }
      // (written to also refuse what is not a number)
      if (!(std::abs(value) < 1.e6))
        return Problem{Code::DAMAGED};
      wave.channels[i][n] = static_cast<float>(value);
    }
  return wave;
}

std::variant<Problem, Version> ForSpeakers(Wave wave)
{
  Version version{wave.sampleRate, std::move(wave.channels), {}};
  std::vector<AEChannel> speakers{AE_CH_NULL};
  if (version.filters.size() > 1)
    speakers = Speakers(version.filters.size(), wave.mask);
  if (speakers.empty())
    return Problem{Code::SPEAKERS, version.filters.size()};
  // A program that measured fewer speakers leaves the others silent. They keep their sound.
  for (size_t i = 0; i < speakers.size(); ++i)
    if (!Silent(version.filters[i]))
      version.routes.push_back({speakers[i], speakers[i], i});
  if (version.routes.empty())
    return Problem{Code::SILENT};
  return version;
}

std::variant<Problem, Recipe> ReadRecipe(std::string_view text)
{
  Lines lines{WithoutMark(text)};
  const auto wrong = [&] { return Problem{Code::LINE, std::max<size_t>(lines.number, 1)}; };

  Recipe recipe;
  size_t inputs = 0;
  size_t outputs = 0;
  uint32_t mask = 0;
  const auto head = lines.Next();
  const auto words = Words(head.value_or(""));
  if (words.size() < 3 || words.size() > 4 || !Number(words[0], recipe.sampleRate) ||
      !Number(words[1], inputs) || !Number(words[2], outputs) || recipe.sampleRate < MIN_RATE ||
      recipe.sampleRate > MAX_RATE)
    return wrong();
  if (words.size() == 4)
  {
    // Always hexadecimal, and Convolver writes it without "0x".
    const bool marked = words[3].starts_with("0x") || words[3].starts_with("0X");
    if (!Number(words[3].substr(marked ? 2 : 0), mask, 16))
      return wrong();
  }
  // The mask says what comes out. What goes in is the same, or the usual for its number.
  const auto to = Speakers(outputs, mask);
  const auto from = inputs == outputs ? to : Speakers(inputs, 0);
  if (to.empty() || from.empty())
    return Problem{Code::SPEAKERS, to.empty() ? outputs : inputs};

  std::vector<double> delays[2];
  for (const size_t side : {0, 1})
  {
    const auto line = lines.Next();
    for (const auto word : Words(line.value_or("")))
      if (!Number(word, delays[side].emplace_back()) || delays[side].back() < 0 ||
          delays[side].back() > 1000)
        return wrong();
    if (delays[side].size() != (side == 0 ? inputs : outputs))
      return wrong();
  }

  size_t routes = 0;
  while (auto line = lines.Next())
  {
    if (line->empty())
      continue;
    Recipe::Part part{WithoutFolder(*line), lines.number, 0, {}};
    const auto channel = lines.Next();
    if (part.file.empty() || !channel || !Number(*channel, part.channel))
      return wrong();
    std::vector<std::pair<size_t, double>> shares[2];
    for (const size_t side : {0, 1})
    {
      const auto list = lines.Next();
      for (const auto word : Words(list.value_or("")))
      {
        auto& [which, level] = shares[side].emplace_back();
        if (!Share(word, side == 0 ? inputs : outputs, which, level))
          return wrong();
      }
      if (shares[side].empty())
        return wrong();
    }
    // (counted before they are made: two long lines are thousands of millions of them)
    if (shares[0].size() * shares[1].size() > MAX_ROUTES - routes)
      return wrong();
    for (const auto& [in, taken] : shares[0])
      for (const auto& [out, given] : shares[1])
        part.routes.push_back(
            {from[in], to[out], 0, taken * given, delays[0][in] + delays[1][out]});
    routes += part.routes.size();
    recipe.parts.push_back(std::move(part));
  }
  if (recipe.parts.empty())
    return wrong();
  return recipe;
}

std::vector<Listed> ReadList(std::string_view text)
{
  Lines lines{WithoutMark(text)};
  std::vector<Listed> files;
  while (files.size() < MAX_FILES)
  {
    const auto line = lines.Next();
    if (!line)
      break;
    if (line->empty())
      continue;
    // The first line of any other text is of numbers.
    const auto kind = line->substr(std::min(line->rfind('.'), line->size() - 1) + 1);
    if (files.empty() && !PEQ::detail::Is(kind, "wav") && !PEQ::detail::Is(kind, "cfg") &&
        !PEQ::detail::Is(kind, "txt"))
      return {};
    files.push_back({WithoutFolder(*line), lines.number});
  }
  return files;
}

std::vector<Named> OtherRates(std::string_view name, unsigned int sampleRate)
{
  // The ways to write each one.
  static constexpr std::pair<unsigned int, std::array<std::string_view, 4>> RATES[]{
      {32000, {"32000", "32", "32", "32"}},      {44100, {"44100", "44.1", "44_1", "44"}},
      {48000, {"48000", "48", "48", "48"}},      {88200, {"88200", "88.2", "88_2", "88"}},
      {96000, {"96000", "96", "96", "96"}},      {176400, {"176400", "176.4", "176_4", "176"}},
      {192000, {"192000", "192", "192", "192"}}, {352800, {"352800", "352.8", "352_8", "352"}},
      {384000, {"384000", "384", "384", "384"}}};
  const auto digit = [&](size_t at)
  { return at < name.size() && name[at] >= '0' && name[at] <= '9'; };
  std::vector<Named> others;
  const auto own = std::find_if(std::begin(RATES), std::end(RATES),
                                [&](const auto& rate) { return rate.first == sampleRate; });
  if (own == std::end(RATES))
    return others;
  for (size_t way = 0; way < own->second.size(); ++way)
  {
    const auto word = own->second[way];
    for (size_t at = name.rfind(word); at != name.npos;
         at = at ? name.rfind(word, at - 1) : name.npos)
    {
      if ((at && digit(at - 1)) || digit(at + word.size()))
        continue;
      for (const auto& [rate, words] : RATES)
      {
        if (rate == sampleRate)
          continue;
        std::string other(name.substr(0, at));
        other += words[way];
        other += name.substr(at + word.size());
        if (std::none_of(others.begin(), others.end(),
                         [&](const Named& known) { return known.name == other; }))
          others.push_back({rate, std::move(other)});
      }
      break;
    }
  }
  return others;
}

namespace
{
template<class T>
void Put(std::string& bytes, T value)
{
  for (size_t i = 0; i < sizeof(T); ++i)
    bytes += static_cast<char>(value >> (8 * i));
}

// Takes them from the start of what is left. Nothing more once something was missing.
struct Reader
{
  std::string_view bytes;
  bool good{true};
  std::string_view Take(size_t count)
  {
    good &= count <= bytes.size();
    const auto taken = bytes.substr(0, good ? count : 0);
    bytes.remove_prefix(taken.size());
    return taken;
  }
  template<class T>
  T Number()
  {
    const auto taken = Take(sizeof(T));
    return good ? Little<T>(taken, 0) : T{};
  }
  double Real(double least, double most)
  {
    const auto value = std::bit_cast<double>(Number<uint64_t>());
    good &= value >= least && value <= most;
    return value;
  }
  // A speaker by its place in a WAV file.
  AEChannel Speaker()
  {
    const auto place = Number<uint8_t>();
    if (place == EVERY)
      return AE_CH_NULL;
    for (const auto& [number, speaker] : PLACES)
      if (number == place)
        return speaker;
    good = false;
    return AE_CH_NULL;
  }
  static constexpr uint8_t EVERY = 0xff;
};

uint8_t Number(AEChannel speaker)
{
  for (const auto& [number, known] : PLACES)
    if (known == speaker)
      return static_cast<uint8_t>(number);
  return Reader::EVERY;
}
} // namespace

std::string Pack(const Room& room)
{
  std::string bytes;
  Put(bytes, static_cast<uint32_t>(room.name.size()));
  bytes += room.name;
  Put(bytes, std::bit_cast<uint64_t>(room.loweredDb));
  Put(bytes, static_cast<uint32_t>(room.versions.size()));
  for (const auto& version : room.versions)
  {
    Put(bytes, static_cast<uint32_t>(version.sampleRate));
    Put(bytes, static_cast<uint32_t>(version.filters.size()));
    for (const auto& filter : version.filters)
    {
      Put(bytes, static_cast<uint32_t>(filter.size()));
      for (const float value : filter)
        Put(bytes, std::bit_cast<uint32_t>(value));
    }
    Put(bytes, static_cast<uint32_t>(version.routes.size()));
    for (const auto& route : version.routes)
    {
      bytes += static_cast<char>(Number(route.from));
      bytes += static_cast<char>(Number(route.to));
      Put(bytes, static_cast<uint32_t>(route.filter));
      Put(bytes, std::bit_cast<uint64_t>(route.level));
      Put(bytes, std::bit_cast<uint64_t>(route.delayMs));
    }
  }
  return bytes;
}

std::optional<Room> Unpack(std::string_view bytes)
{
  Reader reader{bytes};
  Room room;
  room.name = reader.Take(reader.Number<uint32_t>());
  room.loweredDb = reader.Real(0, 200);
  const auto versions = reader.Number<uint32_t>();
  for (uint32_t i = 0; i < versions && reader.good; ++i)
  {
    auto& version = room.versions.emplace_back();
    version.sampleRate = reader.Number<uint32_t>();
    if (version.sampleRate < MIN_RATE || version.sampleRate > MAX_RATE ||
        (i && version.sampleRate <= room.versions[i - 1].sampleRate))
      return {};
    const auto filters = reader.Number<uint32_t>();
    for (uint32_t f = 0; f < filters && reader.good; ++f)
    {
      const auto taps = reader.Number<uint32_t>();
      const auto data = reader.Take(size_t{4} * taps);
      if (!reader.good || taps == 0 || taps > MAX_SECONDS * version.sampleRate)
        return {};
      auto& filter = version.filters.emplace_back(taps);
      for (size_t n = 0; n < taps; ++n)
      {
        filter[n] = std::bit_cast<float>(Little<uint32_t>(data, 4 * n));
        if (!(std::abs(filter[n]) < 1.e6f))
          return {};
      }
    }
    const auto routes = reader.Number<uint32_t>();
    if (routes == 0 || routes > MAX_ROUTES)
      return {};
    for (uint32_t r = 0; r < routes && reader.good; ++r)
    {
      auto& route = version.routes.emplace_back();
      route.from = reader.Speaker();
      route.to = reader.Speaker();
      route.filter = reader.Number<uint32_t>();
      route.level = reader.Real(-1.e6, 1.e6);
      route.delayMs = reader.Real(0, 2000);
      if (route.filter >= version.filters.size() ||
          (route.from == AE_CH_NULL) != (route.to == AE_CH_NULL))
        return {};
    }
  }
  if (!reader.good || !reader.bytes.empty() || room.versions.empty())
    return {};
  return room;
}

namespace
{
size_t SizeOf(const std::vector<std::vector<float>>& all)
{
  size_t size = 0;
  for (const auto& one : all)
    size += one.size() * sizeof(float);
  return size;
}

std::variant<Problem, Version> MakeVersion(const std::string& name,
                                           const std::string& bytes,
                                           const ReadFile& read,
                                           const std::atomic<bool>& stop)
{
  if (bytes.starts_with("RIFF"))
  {
    auto wave = ReadWave(bytes);
    if (const auto* problem = std::get_if<Problem>(&wave))
      return *problem;
    return ForSpeakers(std::move(std::get<Wave>(wave)));
  }
  if (PEQ::detail::Is(name.substr(name.rfind('.') + 1), "wav"))
    return Problem{Code::WAVE};

  // (something else, however large, is wrong from its first line)
  auto text = ReadRecipe(std::string_view(bytes).substr(0, MAX_TEXT));
  if (const auto* problem = std::get_if<Problem>(&text))
    return *problem;
  auto& recipe = std::get<Recipe>(text);
  Version version{recipe.sampleRate, {}, {}};
  std::vector<std::pair<std::string, Wave>> waves;
  size_t size = 0;
  size_t held = 0;
  for (auto& part : recipe.parts)
  {
    auto wave = std::find_if(waves.begin(), waves.end(),
                             [&](const auto& known) { return known.first == part.file; });
    if (wave == waves.end())
    {
      if (stop)
        return Problem{Code::CANCELLED};
      auto file = read(part.file);
      if (const auto* problem = std::get_if<Problem>(&file);
          problem && problem->code == Code::CANCELLED)
        return *problem;
      const Problem missing{Code::MISSING, part.line, part.file};
      if (std::holds_alternative<Problem>(file))
        return missing;
      auto one = ReadWave(std::get<std::string>(file));
      if (const auto* problem = std::get_if<Problem>(&one))
        return problem->code == Code::TOO_LONG ? *problem : missing;
      // (of large files, a text uses little: they are not all kept for the last line)
      held += SizeOf(std::get<Wave>(one).channels);
      if (held > MAX_HELD)
        return Problem{Code::TOO_LARGE};
      waves.emplace_back(part.file, std::move(std::get<Wave>(one)));
      wave = std::prev(waves.end());
      if (wave->second.sampleRate != recipe.sampleRate)
        return missing;
    }
    if (part.channel >= wave->second.channels.size())
      return Problem{Code::LINE, part.line + 1};
    const auto& filter = wave->second.channels[part.channel];
    if (Silent(filter))
      continue;
    size += filter.size() * sizeof(float);
    if (size > MAX_BYTES)
      return Problem{Code::TOO_LARGE};
    for (auto& route : part.routes)
    {
      route.filter = version.filters.size();
      version.routes.push_back(route);
    }
    version.filters.push_back(filter);
  }
  if (version.routes.empty())
    return Problem{Code::SILENT};
  return version;
}

std::variant<Problem, Version> LoadVersion(const std::string& name,
                                           const ReadFile& read,
                                           const std::atomic<bool>& stop)
{
  if (stop)
    return Problem{Code::CANCELLED};
  auto file = read(name);
  if (const auto* problem = std::get_if<Problem>(&file))
    return *problem;
  return MakeVersion(name, std::get<std::string>(file), read, stop);
}

// The versions of one correction, one for each rate, as many as fit.
struct Versions
{
  std::vector<Version> all;
  size_t size{0};
  bool Has(unsigned int rate) const
  {
    return std::any_of(all.begin(), all.end(),
                       [rate](const Version& known) { return known.sampleRate == rate; });
  }
  void Add(Version version)
  {
    const size_t more = SizeOf(version.filters);
    if (Has(version.sampleRate) || size + more > MAX_BYTES)
      return;
    size += more;
    all.push_back(std::move(version));
  }
};
} // namespace

std::variant<Problem, Room> LoadRoom(const std::string& name,
                                     const ReadFile& read,
                                     const std::atomic<bool>& stop)
{
  Room room{name, {}, 0};
  Versions versions;

  auto main = read(name);
  if (const auto* problem = std::get_if<Problem>(&main))
    return *problem;
  const auto& bytes = std::get<std::string>(main);
  const auto files = bytes.starts_with("RIFF")
                         ? std::vector<Listed>{}
                         : ReadList(std::string_view(bytes).substr(0, MAX_TEXT));
  if (!files.empty())
  {
    for (const auto& [file, line] : files)
    {
      auto one = LoadVersion(file, read, stop);
      if (const auto* problem = std::get_if<Problem>(&one))
        return problem->code == Code::CANCELLED || problem->code == Code::TOO_LONG
                   ? *problem
                   : Problem{Code::MISSING, line, file};
      // (of two for the same rate the first one stays, as in Convolver)
      versions.Add(std::move(std::get<Version>(one)));
    }
  }
  else
  {
    auto first = MakeVersion(name, bytes, read, stop);
    if (const auto* problem = std::get_if<Problem>(&first))
      return *problem;
    const auto own = std::get<Version>(first).sampleRate;
    versions.Add(std::move(std::get<Version>(first)));
    for (const auto& [rate, file] : OtherRates(room.name, own))
    {
      if (stop)
        return Problem{Code::CANCELLED};
      if (versions.Has(rate))
        continue;
      // One that is not there or is no good is made from another one.
      auto other = LoadVersion(file, read, stop);
      if (auto* version = std::get_if<Version>(&other); version && version->sampleRate == rate)
        versions.Add(std::move(*version));
    }
  }
  room.versions = std::move(versions.all);
  std::sort(room.versions.begin(), room.versions.end(),
            [](const Version& a, const Version& b) { return a.sampleRate < b.sampleRate; });
  room.loweredDb = MissingDb(room);
  return room;
}

#if defined(TARGET_LINUX)
std::variant<Problem, Room> LoadRoom(const std::string& path, const std::atomic<bool>& stop)
{
  const size_t name = path.rfind('/') + 1;
  const auto read = [&](const std::string& file) -> std::variant<Problem, std::string>
  {
    auto local = PEQ::ReadLocal(path.substr(0, name) + file, MAX_BYTES, stop);
    if (auto* bytes = std::get_if<std::string>(&local))
      return std::move(*bytes);
    switch (std::get<PEQ::InputError>(local))
    {
      case PEQ::InputError::TOO_LARGE:
        return Problem{Code::TOO_LARGE};
      case PEQ::InputError::CANCELLED:
        return Problem{Code::CANCELLED};
      default:
        return Problem{Code::UNREADABLE};
    }
  };
  return LoadRoom(path.substr(name), read, stop);
}
#endif
} // namespace AE::ROOM
