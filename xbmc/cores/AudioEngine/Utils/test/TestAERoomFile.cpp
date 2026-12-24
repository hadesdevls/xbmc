/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AERoomFile.h"

#include <bit>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <stdlib.h>
#include <string>
#include <utility>

#include <gtest/gtest.h>
#if defined(TARGET_LINUX)
#include <sys/resource.h>
#endif

namespace
{
using namespace AE::ROOM;
namespace fs = std::filesystem;
using Samples = std::vector<std::vector<double>>; // One for each channel.

std::string Bytes(uint64_t value, size_t count)
{
  std::string bytes;
  for (size_t i = 0; i < count; ++i)
    bytes += static_cast<char>(value >> (8 * i));
  return bytes;
}

struct Kind
{
  bool real{false};
  unsigned int bits{16};
  bool extensible{false};
  uint32_t mask{0};
};

std::string Wav(unsigned int rate, const Samples& channels, const Kind& kind = {})
{
  const unsigned int frame = static_cast<unsigned int>(channels.size()) * kind.bits / 8;
  std::string format = Bytes(kind.extensible ? 0xfffe
                             : kind.real     ? 3
                                             : 1,
                             2) +
                       Bytes(channels.size(), 2) + Bytes(rate, 4) + Bytes(rate * frame, 4) +
                       Bytes(frame, 2) + Bytes(kind.bits, 2);
  if (kind.extensible)
    format += Bytes(22, 2) + Bytes(kind.bits, 2) + Bytes(kind.mask, 4) +
              Bytes(kind.real ? 3 : 1, 2) +
              std::string("\0\0\0\0\x10\0\x80\0\0\xaa\0\x38\x9b\x71", 14);
  std::string data;
  for (size_t n = 0; n < channels[0].size(); ++n)
    for (const auto& channel : channels)
    {
      const double value = channel[n];
      if (!kind.real)
        data += Bytes(static_cast<uint64_t>(std::llround(std::ldexp(value, kind.bits - 1))),
                      kind.bits / 8);
      else if (kind.bits == 32)
        data += Bytes(std::bit_cast<uint32_t>(static_cast<float>(value)), 4);
      else
        data += Bytes(std::bit_cast<uint64_t>(value), 8);
    }
  // With a piece of another kind before the sound, of an odd length.
  const std::string body = "WAVEfmt " + Bytes(format.size(), 4) + format + "note" + Bytes(3, 4) +
                           std::string("abc\0", 4) + "data" + Bytes(data.size(), 4) + data;
  return "RIFF" + Bytes(body.size(), 4) + body;
}

Code CodeOf(const auto& result)
{
  const auto* problem = std::get_if<Problem>(&result);
  return problem ? problem->code : Code::CANCELLED;
}

const Samples TWO{{0.5, -0.25, 0}, {0.125, 1. / 256, -0.75}};

TEST(TestAERoomFile, WavFilesOfEveryKind)
{
  for (const bool extensible : {false, true})
    for (const auto& [real, bits] :
         {std::pair{false, 16U}, {false, 24U}, {false, 32U}, {true, 32U}, {true, 64U}})
    {
      SCOPED_TRACE(testing::Message() << real << ' ' << bits << ' ' << extensible);
      const auto read = ReadWave(Wav(44100, TWO, {real, bits, extensible, 0x3}));
      const auto* wave = std::get_if<Wave>(&read);
      ASSERT_TRUE(wave);
      EXPECT_EQ(44100U, wave->sampleRate);
      EXPECT_EQ(extensible ? 3U : 0U, wave->mask);
      ASSERT_EQ(2U, wave->channels.size());
      for (size_t i = 0; i < 2; ++i)
        for (size_t n = 0; n < 3; ++n)
          EXPECT_EQ(static_cast<float>(TWO[i][n]), wave->channels[i][n]);
    }
  // (a float file can go over the top)
  const auto loud = ReadWave(Wav(48000, {{3.5}}, {true, 32}));
  EXPECT_EQ(3.5f, std::get<Wave>(loud).channels[0][0]);
}

TEST(TestAERoomFile, WavFilesThatAreNoUse)
{
  const auto good = Wav(48000, TWO);
  EXPECT_EQ(Code::WAVE, CodeOf(ReadWave("")));
  EXPECT_EQ(Code::WAVE, CodeOf(ReadWave("RIFFxxxxAVI ")));
  EXPECT_EQ(Code::WAVE, CodeOf(ReadWave(good.substr(0, 36)))); // Nothing after the format.
  for (size_t size = 60; size < good.size(); ++size)
    EXPECT_EQ(Code::DAMAGED, CodeOf(ReadWave(good.substr(0, size)))) << size;
  EXPECT_EQ(Code::WAVE, CodeOf(ReadWave(Wav(48000, TWO, {false, 8}))));
  EXPECT_EQ(Code::WAVE, CodeOf(ReadWave(Wav(4000, TWO))));
  EXPECT_EQ(Code::WAVE, CodeOf(ReadWave(Wav(768000, TWO))));
  EXPECT_EQ(Code::SILENT, CodeOf(ReadWave(Wav(48000, {{}}))));
  EXPECT_EQ(Code::TOO_LONG, CodeOf(ReadWave(Wav(8000, {std::vector<double>(24001)}))));
  for (const double value : {std::nan(""), HUGE_VAL, 1.e7})
    EXPECT_EQ(Code::DAMAGED, CodeOf(ReadWave(Wav(48000, {{0.5, value}}, {true, 64}))));
  // Half a frame at the end.
  auto odd = good;
  odd.replace(odd.size() - 16, 4, Bytes(11, 4));
  EXPECT_EQ(Code::DAMAGED, CodeOf(ReadWave(odd)));
}

std::vector<AEChannel> For(size_t channels, uint32_t mask, size_t silent = 99)
{
  Wave wave{48000, mask, std::vector<std::vector<float>>(channels, {1.f})};
  if (silent < channels)
    wave.channels[silent][0] = 0;
  const auto version = ForSpeakers(std::move(wave));
  std::vector<AEChannel> speakers;
  if (const auto* made = std::get_if<Version>(&version))
    for (const auto& route : made->routes)
    {
      EXPECT_EQ(route.from, route.to);
      EXPECT_EQ(1, route.level);
      speakers.push_back(route.from);
    }
  else
    EXPECT_EQ(channels == 1 ? Code::SILENT : Code::SPEAKERS, CodeOf(version));
  return speakers;
}

TEST(TestAERoomFile, WhichSpeakerEachChannelIsFor)
{
  using Speakers = std::vector<AEChannel>;
  EXPECT_EQ(Speakers{AE_CH_NULL}, For(1, 0));
  EXPECT_EQ(Speakers{AE_CH_NULL}, For(1, 0x4)); // Mono files are marked as the centre.
  EXPECT_EQ((Speakers{AE_CH_FL, AE_CH_FR}), For(2, 0));
  EXPECT_EQ((Speakers{AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE, AE_CH_BL, AE_CH_BR}), For(6, 0));
  EXPECT_EQ((Speakers{AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE, AE_CH_SL, AE_CH_SR}), For(6, 0x60f));
  EXPECT_EQ(
      (Speakers{AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE, AE_CH_BL, AE_CH_BR, AE_CH_SL, AE_CH_SR}),
      For(8, 0));
  EXPECT_EQ((Speakers{AE_CH_FL, AE_CH_FR, AE_CH_LFE}), For(3, 0xb));
  EXPECT_EQ((Speakers{AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_BL, AE_CH_BR}), For(6, 0, 3));
  EXPECT_EQ(Speakers{}, For(1, 0, 0)); // All of it is silent.
  EXPECT_EQ(Speakers{}, For(3, 0)); // Nobody can know.
  EXPECT_EQ(Speakers{}, For(2, 0x7));
  EXPECT_EQ(Speakers{}, For(2, 0x3000)); // Above the head.
}

TEST(TestAERoomFile, TheTextOfConvolver)
{
  const auto read = ReadRecipe("\xef\xbb\xbf"
                               "44100 2 2 0\r\n"
                               "0 0\r\n"
                               "0 2.5\r\n"
                               "C:\\Filters\\left.wav\r\n"
                               "0\r\n"
                               "0.0\r\n"
                               "0.0\r\n"
                               "\r\n"
                               "/home/me/cross.wav\n"
                               "1\n"
                               "1 0.5\n"
                               "-1.25 0\n");
  const auto* recipe = std::get_if<Recipe>(&read);
  ASSERT_TRUE(recipe);
  EXPECT_EQ(44100U, recipe->sampleRate);
  ASSERT_EQ(2U, recipe->parts.size());
  EXPECT_EQ("left.wav", recipe->parts[0].file);
  EXPECT_EQ(4U, recipe->parts[0].line);
  EXPECT_EQ((std::vector<Route>{{AE_CH_FL, AE_CH_FL, 0, 1, 0}}), recipe->parts[0].routes);
  EXPECT_EQ("cross.wav", recipe->parts[1].file);
  EXPECT_EQ(9U, recipe->parts[1].line);
  EXPECT_EQ(1U, recipe->parts[1].channel);
  EXPECT_EQ((std::vector<Route>{{AE_CH_FR, AE_CH_FR, 0, -0.25, 2.5},
                                {AE_CH_FR, AE_CH_FL, 0, 1, 0},
                                {AE_CH_FL, AE_CH_FR, 0, -0.125, 2.5},
                                {AE_CH_FL, AE_CH_FL, 0, 0.5, 0}}),
            recipe->parts[1].routes);

  // Two channels come in and a subwoofer goes out as well.
  const auto more = ReadRecipe("48000 2 3 0xb\n0 0\n0 0 0\na.wav\n0\n0.0\n2.0\n");
  ASSERT_TRUE(std::holds_alternative<Recipe>(more));
  EXPECT_EQ((std::vector<Route>{{AE_CH_FL, AE_CH_LFE, 0, 1, 0}}),
            std::get<Recipe>(more).parts[0].routes);
}

TEST(TestAERoomFile, TheSpeakersOfATextInHexadecimal)
{
  // The masks that the manual of Convolver gives: "33" is of four speakers, not thirty-three.
  const auto outputs = [](size_t count, const std::string& mask)
  {
    std::string text = "48000 2 " + std::to_string(count) + ' ' + mask + "\n0 0\n";
    for (size_t i = 0; i < count; ++i)
      text += "0 ";
    text += '\n';
    for (size_t i = 0; i < count; ++i)
      text += "a.wav\n0\n0.0\n" + std::to_string(i) + ".0\n";
    const auto read = ReadRecipe(text);
    std::vector<AEChannel> speakers;
    if (const auto* recipe = std::get_if<Recipe>(&read))
      for (const auto& part : recipe->parts)
        speakers.push_back(part.routes[0].to);
    return speakers;
  };
  using Speakers = std::vector<AEChannel>;
  EXPECT_EQ((Speakers{AE_CH_FL, AE_CH_FR, AE_CH_BL, AE_CH_BR}), outputs(4, "33"));
  const Speakers six{AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE, AE_CH_BL, AE_CH_BR};
  for (const auto* mask : {"3F", "3f", "0x3f", "0X3F", "0"})
    EXPECT_EQ(six, outputs(6, mask)) << mask;
  EXPECT_EQ(
      (Speakers{AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE, AE_CH_BL, AE_CH_BR, AE_CH_SL, AE_CH_SR}),
      outputs(8, "63F"));
  EXPECT_EQ(Speakers{}, outputs(6, "63"));
  EXPECT_EQ(Speakers{}, outputs(8, "1599"));
}

#if defined(TARGET_LINUX)
TEST(TestAERoomFile, LongLinesOfATextAreRefusedBeforeTheyTakeMemory)
{
  std::string line;
  for (int i = 0; i < 5000; ++i)
    line += "0 ";
  const auto most = []
  {
    rusage used{};
    getrusage(RUSAGE_SELF, &used);
    return used.ru_maxrss / 1024;
  };
  const auto before = most();
  EXPECT_EQ(Code::LINE, CodeOf(ReadRecipe("48000 2 2 0\n0 0\n0 0\na.wav\n0\n" + line + "\n" + line + "\n")));
  EXPECT_LT(most() - before, 100) << "MB";
}
#endif

TEST(TestAERoomFile, LinesOfATextThatCannotBeUsed)
{
  struct Case
  {
    const char* text;
    Code code;
    size_t line;
  };
  for (const auto& [text, code, line] :
       {Case{"", Code::LINE, 1}, Case{"some words", Code::LINE, 1}, Case{"48000 2", Code::LINE, 1},
        Case{"48000 2 2 0 0", Code::LINE, 1}, Case{"10 2 2 0\n", Code::LINE, 1},
        Case{"48000 2 2 0xzz\n", Code::LINE, 1}, Case{"48000 2 2 0x\n", Code::LINE, 1},
        Case{"48000 2 2 0\n0 0\n0 0\na.wav\n0\n-0.0\n0.0\n", Code::LINE, 6},
        Case{"48000 3 3 0\n", Code::SPEAKERS, 3}, Case{"48000 2 2 0\n0\n0 0\n", Code::LINE, 2},
        Case{"48000 2 2 0\n0 0\n0 -1\n", Code::LINE, 3},
        Case{"48000 2 2 0\n0 0\n0 1e2\n", Code::LINE, 3},
        Case{"48000 2 2 0\n0 0\n0 0\n", Code::LINE, 3},
        Case{"48000 2 2 0\n0 0\n0 0\na.wav\nx\n0\n0\n", Code::LINE, 5},
        Case{"48000 2 2 0\n0 0\n0 0\na.wav\n0\n2.0\n0\n", Code::LINE, 6},
        Case{"48000 2 2 0\n0 0\n0 0\na.wav\n0\n0.0\n0.x\n", Code::LINE, 7},
        Case{"48000 2 2 0\n0 0\n0 0\na.wav\n0\n0.0\n", Code::LINE, 6}})
  {
    const auto read = ReadRecipe(text);
    const auto* problem = std::get_if<Problem>(&read);
    ASSERT_TRUE(problem) << text;
    EXPECT_EQ(code, problem->code) << text;
    EXPECT_EQ(line, problem->line) << text;
  }
  std::string many = "48000 8 8 0\n0 0 0 0 0 0 0 0\n0 0 0 0 0 0 0 0\n";
  const std::string all = "a.wav\n0\n0 1 2 3 4 5 6 7\n0 1 2 3 4 5 6 7\n";
  EXPECT_TRUE(std::holds_alternative<Recipe>(ReadRecipe(many + all)));
  EXPECT_EQ(Code::LINE, CodeOf(ReadRecipe(many + all + "a.wav\n0\n0\n0\n")));
}

TEST(TestAERoomFile, AListOfFiles)
{
  const auto files = ReadList("\xef\xbb\xbf"
                              "\r\n"
                              "C:\\Filters\\Room 48.CFG\r\n"
                              "\r\n"
                              " /home/me/room.wav \n"
                              "whatever");
  ASSERT_EQ(3U, files.size());
  EXPECT_EQ("Room 48.CFG", files[0].file);
  EXPECT_EQ(2U, files[0].line);
  EXPECT_EQ("room.wav", files[1].file);
  EXPECT_EQ(4U, files[1].line);
  EXPECT_EQ("whatever", files[2].file);
  EXPECT_EQ(5U, files[2].line);
  for (const auto* text :
       {"", "\n\n", "48000 2 2 0\n0 0\n0 0\na.wav\n0\n0\n0\n", "wav", "a.", "a letter.\na.wav\n"})
    EXPECT_TRUE(ReadList(text).empty()) << text;
}

TEST(TestAERoomFile, NamesForOtherRates)
{
  const auto has =
      [](std::string_view name, unsigned int rate, unsigned int other, std::string_view wanted)
  {
    for (const auto& [sampleRate, made] : OtherRates(name, rate))
      if (sampleRate == other && made == wanted)
        return true;
    return false;
  };
  EXPECT_TRUE(has("Room 48000.wav", 48000, 44100, "Room 44100.wav"));
  EXPECT_TRUE(has("Room 48 kHz.wav", 48000, 44100, "Room 44.1 kHz.wav"));
  EXPECT_TRUE(has("Room 48k.wav", 48000, 88200, "Room 88_2k.wav"));
  EXPECT_TRUE(has("Room 44.1 kHz.wav", 44100, 96000, "Room 96 kHz.wav"));
  EXPECT_TRUE(has("96_room.cfg", 96000, 192000, "192_room.cfg"));
  EXPECT_TRUE(has("48 speakers 48.wav", 48000, 96000, "48 speakers 96.wav")); // The last one.
  EXPECT_TRUE(OtherRates("Room.wav", 48000).empty());
  EXPECT_TRUE(OtherRates("Room 44100.wav", 48000).empty()); // It is not what the file has.
  EXPECT_TRUE(OtherRates("Room 1480.wav", 48000).empty());
  EXPECT_TRUE(OtherRates("Room 50000.wav", 50000).empty());
}

TEST(TestAERoomFile, InBytesAndBack)
{
  const Room room{"caf\xc3\xa9.wav",
                  {{44100,
                    {{1, -0.5f, 1.e-30f}, {3}},
                    {{AE_CH_FL, AE_CH_LFE, 0, -0.25, 2.5}, {AE_CH_SR, AE_CH_BC, 1}}},
                   {48000, {{0.5f}}, {{AE_CH_NULL, AE_CH_NULL, 0}}}},
                  3.7};
  const auto bytes = Pack(room);
  const auto back = Unpack(bytes);
  ASSERT_TRUE(back);
  EXPECT_EQ(room, *back);
  for (size_t size = 0; size < bytes.size(); ++size)
    EXPECT_FALSE(Unpack(std::string_view(bytes).substr(0, size))) << size;
  EXPECT_FALSE(Unpack(bytes + 'x'));
  // None of them can make it read or write beyond what there is.
  for (size_t at = 0; at < bytes.size(); ++at)
    for (const char value : {'\0', '\x7f', '\xff'})
    {
      auto wrong = bytes;
      wrong[at] = value;
      const auto read = Unpack(wrong);
      for (const auto& version : read ? read->versions : std::vector<Version>{})
        for (const auto& route : version.routes)
          ASSERT_LT(route.filter, version.filters.size());
    }
}

// Files that are in no folder, as those that come from somewhere else.
struct Files
{
  std::map<std::string, std::string> files;
  std::vector<std::string> asked{};
  std::atomic<bool> stop{false};
  auto Load(const std::string& name)
  {
    asked.clear();
    return LoadRoom(
        name,
        [this](const std::string& file) -> std::variant<Problem, std::string>
        {
          asked.push_back(file);
          const auto found = files.find(file);
          if (found == files.end())
            return Problem{Code::UNREADABLE};
          return found->second;
        },
        stop);
  }
};

TEST(TestAERoomFile, FilesFromAnywhere)
{
  Files room{{{"a.wav", Wav(48000, TWO)},
              {"b 44.1.wav", Wav(44100, TWO)},
              {"list.txt", "C:\\rooms\\room.cfg\n../../b 44.1.wav\n"},
              {"room.cfg", "48000 2 2 0\n0 0\n0 0\n/etc/a.wav\n1\n0.0\n0.0\n"}}};
  const auto read = room.Load("list.txt");
  const auto* found = std::get_if<Room>(&read);
  ASSERT_TRUE(found);
  EXPECT_EQ("list.txt", found->name);
  EXPECT_EQ(2U, found->versions.size());
  // Whoever has the files is only asked for names.
  EXPECT_EQ((std::vector<std::string>{"list.txt", "room.cfg", "a.wav", "b 44.1.wav"}), room.asked);

  room.stop = true;
  EXPECT_EQ(Code::CANCELLED, CodeOf(room.Load("list.txt")));
  EXPECT_EQ(1U, room.asked.size());
}

// Whatever is written in them, they are read or they are not, and nothing else happens.
TEST(TestAERoomFile, FilesThatSomebodyChanged)
{
  const std::string wave = Wav(48000, TWO, {false, 24, true, 3});
  const std::string text = "48000 2 2 3\n0 2.5\n0 0\na.wav\n1\n0.0 1.5\n-1.0 0.0\n";
  Files room{{{"a.wav", wave}, {"room.cfg", text}, {"list.txt", "a.wav\nroom.cfg\n"}}};
  ASSERT_TRUE(std::holds_alternative<Room>(room.Load("room.cfg")));
  ASSERT_TRUE(std::holds_alternative<Room>(room.Load("list.txt")));
  size_t good = 0;
  const auto look = [&](const std::string& bytes, const std::string& name)
  {
    const auto before = std::exchange(room.files[name], bytes);
    for (const char* first : {"a.wav", "room.cfg", "list.txt"})
    {
      const auto read = room.Load(first);
      const auto* found = std::get_if<Room>(&read);
      good += found != nullptr;
      for (const auto& version : found ? found->versions : std::vector<Version>{})
      {
        ASSERT_TRUE(version.sampleRate >= 8000 && version.sampleRate <= 384000);
        ASSERT_FALSE(version.routes.empty());
        for (const auto& route : version.routes)
        {
          ASSERT_LT(route.filter, version.filters.size());
          ASSERT_TRUE(std::isfinite(route.level) && route.delayMs >= 0 && route.delayMs < 10000);
        }
        for (const auto& filter : version.filters)
          for (const float value : filter)
            ASSERT_TRUE(std::isfinite(value));
      }
    }
    room.files[name] = before;
  };
  for (const auto& [name, whole] : {std::pair("a.wav", wave), std::pair("room.cfg", text)})
    for (size_t at = 0; at < whole.size(); ++at)
    {
      SCOPED_TRACE(name + std::to_string(at));
      look(whole.substr(0, at), name);
      for (const char value : {'\0', '\x01', '\x7f', '\x80', '\xff', '9', '-', '\n'})
      {
        auto wrong = whole;
        wrong[at] = value;
        look(wrong, name);
      }
    }
  EXPECT_GT(good, 0U);
}

TEST(TestAERoomFile, FilesThatAskForTooMuch)
{
  // As many names as there are bytes for: only the first ones count.
  std::string names;
  for (int i = 0; i < 100000; ++i)
    names += "a.wav\n";
  Files room{{{"a.wav", Wav(48000, TWO)}, {"list.txt", names}}};
  const auto read = room.Load("list.txt");
  ASSERT_TRUE(std::holds_alternative<Room>(read));
  EXPECT_EQ(1 + MAX_FILES, room.asked.size());

  // Something else with the name of a text is wrong from its first line, however long it is.
  room.files["list.txt"] = std::string(MAX_TEXT * 4, '\n') + "a.wav\n";
  EXPECT_EQ(Code::LINE, CodeOf(room.Load("list.txt")));
  EXPECT_EQ(1U, room.asked.size());

  // Large files of which it uses one channel each: they do not all stay open.
  const std::string sound(384000 * 3, '\x40');
  std::string wave = "WAVEfmt " + Bytes(16, 4) + Bytes(1, 2) + Bytes(8, 2) + Bytes(48000, 4) +
                     Bytes(48000 * 16, 4) + Bytes(16, 2) + Bytes(16, 2) + "data" +
                     Bytes(8 * 48000 * 16 / 8 * 3, 4);
  while (wave.size() < 44 - 8 + 48000 * 16 * 3)
    wave += sound;
  wave.resize(44 - 8 + 48000 * 16 * 3);
  std::string text = "48000 1 1 4\n0\n0\n";
  room.files.clear();
  for (size_t i = 0; i < MAX_ROUTES; ++i)
  {
    const auto name = std::to_string(i) + ".wav";
    room.files[name] = "RIFF" + Bytes(wave.size(), 4) + wave;
    text += name + "\n0\n0\n0\n";
  }
  room.files["room.cfg"] = text;
  EXPECT_EQ(Code::TOO_LARGE, CodeOf(room.Load("room.cfg")));
  EXPECT_LT(room.asked.size(), MAX_ROUTES);
}

#if defined(TARGET_LINUX)
struct TestAERoomFolder : testing::Test
{
  void SetUp() override
  {
    auto pattern = (fs::temp_directory_path() / "room-XXXXXX").string();
    ASSERT_NE(nullptr, mkdtemp(pattern.data()));
    folder = pattern;
  }
  void TearDown() override
  {
    if (!folder.empty())
      fs::remove_all(folder);
  }
  void Put(const std::string& name, const std::string& bytes) const
  {
    std::ofstream(folder / name, std::ios::binary) << bytes;
  }
  auto Load(const std::string& name) const { return LoadRoom((folder / name).string(), stop); }

  fs::path folder;
  std::atomic<bool> stop{false};
};

TEST_F(TestAERoomFolder, AllTheRatesOfOneName)
{
  Put("Room 48.wav", Wav(48000, TWO));
  Put("Room 44.1.wav", Wav(44100, {{0.25}}));
  Put("Room 96.wav", Wav(48000, TWO)); // Not what its name says.
  Put("Room 192.wav", "nothing");
  Put("Other 88.2.wav", Wav(88200, TWO));
  const auto read = Load("Room 48.wav");
  const auto* room = std::get_if<Room>(&read);
  ASSERT_TRUE(room);
  EXPECT_EQ("Room 48.wav", room->name);
  ASSERT_EQ(2U, room->versions.size());
  EXPECT_EQ(44100U, room->versions[0].sampleRate);
  EXPECT_EQ(1U, room->versions[0].filters.size());
  EXPECT_EQ(48000U, room->versions[1].sampleRate);
  EXPECT_EQ(2U, room->versions[1].filters.size());
  EXPECT_EQ(0, room->loweredDb);
}

TEST_F(TestAERoomFolder, ATextWithItsFiles)
{
  Put("a.wav", Wav(48000, TWO));
  Put("b.wav", Wav(48000, {{2, 0}}, {true, 32}));
  const std::string head = "48000 2 2 0\n0 0\n0 0\n";
  Put("room.cfg", head + "a.wav\n1\n0.0\n0.0\nD:\\b.wav\n0\n1.0\n1.0\n");
  const auto read = Load("room.cfg");
  const auto* room = std::get_if<Room>(&read);
  ASSERT_TRUE(room);
  ASSERT_EQ(1U, room->versions.size());
  const auto& version = room->versions[0];
  ASSERT_EQ(2U, version.filters.size());
  EXPECT_EQ((std::vector<float>{0.125f, 1.f / 256, -0.75f}), version.filters[0]);
  EXPECT_EQ((std::vector<Route>{{AE_CH_FL, AE_CH_FL, 0}, {AE_CH_FR, AE_CH_FR, 1}}), version.routes);
  EXPECT_NEAR(6.1, room->loweredDb, 1.e-9);

  const auto problem = [&](const std::string& text)
  {
    Put("bad.cfg", head + text);
    const auto result = Load("bad.cfg");
    const auto* found = std::get_if<Problem>(&result);
    return found ? *found : Problem{Code::CANCELLED};
  };
  const auto missing = problem("a.wav\n0\n0\n0\nc.wav\n0\n0\n0\n");
  EXPECT_EQ(Code::MISSING, missing.code);
  EXPECT_EQ(8U, missing.line);
  EXPECT_EQ("c.wav", missing.name);
  EXPECT_EQ(Code::LINE, problem("a.wav\n2\n0\n0\n").code);
  EXPECT_EQ(5U, problem("a.wav\n2\n0\n0\n").line);
  Put("slow.wav", Wav(44100, TWO));
  EXPECT_EQ(Code::MISSING, problem("slow.wav\n0\n0\n0\n").code);
  Put("silent.wav", Wav(48000, {{0, 0}}));
  EXPECT_EQ(Code::SILENT, problem("silent.wav\n0\n0\n0\n").code);
  EXPECT_EQ(Code::MISSING, problem("..\n0\n0\n0\n").code);
}

TEST_F(TestAERoomFolder, AListWithItsFiles)
{
  Put("a.wav", Wav(48000, TWO));
  Put("a.cfg", "48000 2 2 3\n0 0\n0 0\na.wav\n1\n0.0\n0.0\n");
  Put("b 44.1.wav", Wav(44100, TWO));
  Put("b 96.wav", Wav(96000, TWO)); // The list does not name it.
  Put("list.txt", "D:\\a.cfg\nb 44.1.wav\na.wav\n");
  const auto read = Load("list.txt");
  const auto* room = std::get_if<Room>(&read);
  ASSERT_TRUE(room);
  EXPECT_EQ("list.txt", room->name);
  ASSERT_EQ(2U, room->versions.size());
  EXPECT_EQ(44100U, room->versions[0].sampleRate);
  EXPECT_EQ(2U, room->versions[0].filters.size());
  EXPECT_EQ(48000U, room->versions[1].sampleRate);
  EXPECT_EQ(1U, room->versions[1].filters.size()); // Of two, the first one.

  const auto problem = [&](const std::string& text)
  {
    Put("bad.txt", text);
    const auto result = Load("bad.txt");
    const auto* found = std::get_if<Problem>(&result);
    return found ? *found : Problem{Code::CANCELLED};
  };
  const auto missing = problem("a.wav\n\nc.wav\n");
  EXPECT_EQ(Code::MISSING, missing.code);
  EXPECT_EQ(3U, missing.line);
  EXPECT_EQ("c.wav", missing.name);
  EXPECT_EQ(Code::MISSING, problem("a.wav\nlist.txt\n").code); // No lists of lists.
  EXPECT_EQ(Code::MISSING, problem("bad.txt\n").code);
}

TEST_F(TestAERoomFolder, FilesThatCannotBeRead)
{
  EXPECT_EQ(Code::UNREADABLE, CodeOf(Load("nothing.wav")));
  Put("words.wav", "48000 2 2 0\n");
  EXPECT_EQ(Code::WAVE, CodeOf(Load("words.wav")));
  Put("words.txt", "a letter\n");
  EXPECT_EQ(Code::LINE, CodeOf(Load("words.txt")));
  Put("big.wav", "");
  fs::resize_file(folder / "big.wav", MAX_BYTES + 1);
  EXPECT_EQ(Code::TOO_LARGE, CodeOf(Load("big.wav")));
  Put("one.wav", Wav(48000, TWO));
  fs::create_symlink("one.wav", folder / "link.wav");
  EXPECT_EQ(Code::UNREADABLE, CodeOf(Load("link.wav")));
  stop = true;
  EXPECT_EQ(Code::CANCELLED, CodeOf(Load("one.wav")));
}
#endif
} // namespace
