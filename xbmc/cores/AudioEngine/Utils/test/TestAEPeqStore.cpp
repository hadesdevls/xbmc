/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEPeqStore.h"

#if defined(TARGET_LINUX)
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include <gtest/gtest.h>
#include <stdlib.h>

namespace
{
using namespace AE::PEQ;
namespace fs = std::filesystem;

Choice Chosen(const std::string& text, bool on = true)
{
  return {std::make_shared<const Filters>(std::get<Filters>(Import(text))), on};
}

struct TestAEPeqStore : testing::Test
{
  void SetUp() override
  {
    auto pattern = (fs::temp_directory_path() / "peq-XXXXXX").string();
    ASSERT_NE(nullptr, mkdtemp(pattern.data()));
    folder = pattern;
    file = folder / "equalizer.txt";
  }
  void TearDown() override
  {
    if (!folder.empty())
      fs::remove_all(folder);
  }
  static std::string Bytes(const fs::path& path)
  {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), {}};
  }
  static void Put(const fs::path& path, const std::string& bytes)
  {
    std::ofstream(path, std::ios::binary) << bytes;
  }
  // A damaged file gives no filters at all, and says that it is damaged.
  bool Damaged() const
  {
    const auto saved = LoadChoice(file);
    return saved.damaged && saved.choice == Choice{};
  }
  size_t Files() const { return std::distance(fs::directory_iterator(folder), {}); }

  fs::path folder, file;
};

TEST_F(TestAEPeqStore, KeepsTheTextAndTheAnswers)
{
  const auto none = LoadChoice(file);
  EXPECT_FALSE(none.damaged);
  EXPECT_EQ(Choice{}, none.choice);
  for (const std::string text :
       {"Preamp: -6 dB", "Filter 1: ON PK Fc 1000 Hz Gain 4.5 dB Q 1\r\n# caf\xc3\xa9\r\n\r\n"})
    for (const bool on : {true, false})
    {
      const auto choice = Chosen(text, on);
      ASSERT_TRUE(SaveChoice(file, choice));
      EXPECT_EQ(1u, Files());
      const auto saved = LoadChoice(file);
      EXPECT_FALSE(saved.damaged);
      ASSERT_TRUE(saved.choice.filters);
      EXPECT_EQ(on, saved.choice.on);
      EXPECT_EQ(text, saved.choice.filters->text);
      EXPECT_EQ(choice.filters->loweredDb, saved.choice.filters->loweredDb);
      EXPECT_EQ(text.size() > 20 ? 4.5 : 0, saved.choice.filters->loweredDb);
      // It also stays a file of filters that other programs can open.
      EXPECT_TRUE(Bytes(file).ends_with("\n" + text));
      EXPECT_TRUE(std::holds_alternative<Filters>(Import(Bytes(file))));
    }
  // The answer is kept, even if another version would ask for other dB.
  auto agreed = *Chosen("Filter: ON PK Fc 1000 Hz Gain 4.5 dB Q 1").filters;
  agreed.loweredDb = 7.3;
  ASSERT_TRUE(SaveChoice(file, {std::make_shared<const Filters>(agreed), true}));
  EXPECT_EQ(7.3, LoadChoice(file).choice.filters->loweredDb);
  ASSERT_TRUE(SaveChoice(file, {}));
  EXPECT_EQ(0u, Files());
  EXPECT_FALSE(LoadChoice(file).damaged);
  EXPECT_TRUE(SaveChoice(file, {}));
}

TEST_F(TestAEPeqStore, NoDamageIsTakenForFilters)
{
  ASSERT_TRUE(SaveChoice(file, Chosen("Preamp: -20 dB\nFilter: ON PK Fc 90 Hz Gain -3 dB Q 1\n")));
  const auto good = Bytes(file);
  for (size_t i = 0; i < good.size(); ++i)
  {
    Put(file, good.substr(0, i));
    ASSERT_TRUE(Damaged()) << "cut at " << i;
    auto changed = good;
    changed[i] ^= 1;
    Put(file, changed);
    ASSERT_TRUE(Damaged()) << "changed at " << i;
  }
  for (const auto& other : {good + "\n", good + good, std::string("Preamp: -20 dB"),
                            good + std::string(MAX_BYTES + 200, '\n')})
  {
    Put(file, other);
    EXPECT_TRUE(Damaged());
  }
  Put(file, good);
  EXPECT_TRUE(LoadChoice(file).choice.on);
  const auto real = folder / "real.txt";
  fs::rename(file, real);
  fs::create_symlink(real, file);
  EXPECT_TRUE(Damaged());
  fs::remove(file);
  fs::create_directory(file);
  EXPECT_TRUE(Damaged());
  fs::remove(file);
  ASSERT_EQ(0, mkfifo(file.c_str(), 0600));
  EXPECT_TRUE(Damaged());
}

TEST_F(TestAEPeqStore, ADamagedFileIsKept)
{
  for (const bool filters : {true, false})
  {
    Put(file, "not ours");
    ASSERT_TRUE(Damaged());
    EXPECT_EQ("not ours", Bytes(file));
    ASSERT_TRUE(SaveChoice(file, filters ? Chosen("Preamp: -6 dB") : Choice{}));
    EXPECT_EQ("not ours", Bytes(file.string() + ".damaged"));
    EXPECT_EQ(filters, LoadChoice(file).choice.on);
    EXPECT_FALSE(LoadChoice(file).damaged);
    EXPECT_EQ(filters ? 2u : 1u, Files());
    fs::remove(file);
    fs::remove(file.string() + ".damaged");
  }
}

TEST_F(TestAEPeqStore, AFailureLeavesTheLastFile)
{
  EXPECT_FALSE(SaveChoice((folder / "missing" / "equalizer.txt").string(), Chosen("Preamp: -6 dB")));
  ASSERT_TRUE(SaveChoice(file, Chosen("Preamp: -6 dB")));
  const auto good = Bytes(file);
  // What a loss of power left does not matter. Something else in its place does.
  const auto next = file.string() + ".new";
  Put(next, "half");
  EXPECT_TRUE(SaveChoice(file, Chosen("Preamp: -6 dB")));
  EXPECT_EQ(1u, Files());
  EXPECT_EQ(good, Bytes(file));
  fs::create_directory(next);
  Put(fs::path(next) / "other", "x");
  EXPECT_FALSE(SaveChoice(file, Chosen("Preamp: -9 dB")));
  EXPECT_EQ(good, Bytes(file));
}

TEST_F(TestAEPeqStore, EachOutputHasItsFile)
{
  const std::string tv = "0123456789abcdef", phones = "fedcba9876543210";
  EXPECT_EQ(file, OwnFile(file, ""));
  EXPECT_EQ(folder / ("equalizer-" + tv + ".txt"), OwnFile(file, tv));
  std::vector<std::string> damaged;
  EXPECT_TRUE(LoadOwn(file, damaged).empty());

  const auto general = Chosen("Preamp: -6 dB"), own = Chosen("Preamp: -20 dB", false);
  ASSERT_TRUE(SaveChoice(file, general));
  ASSERT_TRUE(SaveChoice(OwnFile(file, tv), own));
  ASSERT_TRUE(SaveChoice(OwnFile(file, phones), general));
  // What is not one of them is not read, whatever it holds.
  for (const std::string name : {"equalizer-0123456789abcdeg.txt", "equalizer-0123456789ABCDEF.txt",
                                 "equalizer-0123456789abcdef.txt.new", "equalizer-0123456789abcde.txt",
                                 "equalizes-0123456789abcdef.txt"})
    Put(folder / name, Bytes(file));
  auto all = LoadOwn(file, damaged);
  EXPECT_TRUE(damaged.empty());
  ASSERT_EQ(2u, all.size());
  EXPECT_EQ("Preamp: -20 dB", all.at(tv).filters->text);
  EXPECT_FALSE(all.at(tv).on);
  EXPECT_TRUE(all.at(phones).on);
  EXPECT_EQ("Preamp: -6 dB", LoadChoice(file).choice.filters->text);

  // One that cannot be trusted leaves the rest alone.
  Put(OwnFile(file, tv), "Preamp: -20 dB");
  all = LoadOwn(file, damaged);
  EXPECT_EQ(std::vector<std::string>{OwnFile(file, tv)}, damaged);
  EXPECT_EQ(1u, all.count(phones));
  EXPECT_EQ(0u, all.count(tv));
  // Back to the general one: no file, and after a restart none either.
  ASSERT_TRUE(SaveChoice(OwnFile(file, phones), {}));
  damaged.clear();
  EXPECT_TRUE(LoadOwn(file, damaged).empty());
  EXPECT_TRUE(LoadOwn("/nowhere/equalizer.txt", damaged).empty());
}
} // namespace
#endif
