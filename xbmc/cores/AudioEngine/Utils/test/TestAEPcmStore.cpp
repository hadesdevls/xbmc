/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEPcmStore.h"
#include "cores/AudioEngine/Utils/AERoomDesign.h"
#include "cores/AudioEngine/Utils/AESpeakers.h"

#if defined(TARGET_LINUX)
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdlib.h>
#include <string>
#include <vector>

#include <gtest/gtest.h>

// The files of the room correction and of the speakers. Those of the equalizer, and what they
// have in common, are in TestAEPeqStore.
namespace
{
using namespace AE;
using namespace AE::SOUND;
namespace fs = std::filesystem;

ROOM::Choice Chosen(const ROOM::Correction*)
{
  ROOM::Version version{48000, {{0.5f, -0.25f, 1.e-9f}, {1}}, {{AE_CH_FL, AE_CH_FL, 0, 0.5, 2.5}}};
  return {std::make_shared<const ROOM::Room>(ROOM::Room{"room\n48.wav", {std::move(version)}, 3.5}),
          true};
}

SPEAKERS::Choice Chosen(const SPEAKERS::Trimmed*)
{
  SPEAKERS::SpeakerSet set;
  set.cuts[0] = 80;
  set.Put(AE_CH_FL, {-2.5, 2.4});
  return {std::make_shared<const SPEAKERS::SpeakerSet>(set), true};
}

template<class Kind>
struct TestAEPcmStore : testing::Test
{
  void SetUp() override
  {
    auto pattern = (fs::temp_directory_path() / "pcm-XXXXXX").string();
    ASSERT_NE(nullptr, mkdtemp(pattern.data()));
    folder = pattern;
    file = folder / "sound.bin";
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

  fs::path folder, file;
};
using Kinds = testing::Types<ROOM::Correction, SPEAKERS::Trimmed>;
TYPED_TEST_SUITE(TestAEPcmStore, Kinds);

TYPED_TEST(TestAEPcmStore, EachOutputHasItsFile)
{
  auto chosen = Chosen(static_cast<const TypeParam*>(nullptr));
  const std::string file = this->file, key = "0123456789abcdef";
  const auto own = OwnFile(file, key);
  EXPECT_EQ(this->folder / ("sound-" + key + ".bin"), own);
  EXPECT_FALSE(LoadChoice<TypeParam>(own).damaged);
  for (const bool on : {true, false})
  {
    chosen.on = on;
    ASSERT_TRUE(SaveChoice<TypeParam>(own, chosen));
    std::vector<std::string> damaged;
    const auto all = LoadOwn<TypeParam>(file, damaged);
    EXPECT_TRUE(damaged.empty());
    ASSERT_EQ(1u, all.size());
    EXPECT_EQ(on, all.at(key).on);
    ASSERT_TRUE(all.at(key).filters);
    EXPECT_EQ(*chosen.filters, *all.at(key).filters);
  }
  // Removed: no file either.
  SaveNewest<TypeParam> saves;
  saves.Want(own, {});
  EXPECT_TRUE(saves.Write());
  EXPECT_FALSE(fs::exists(own));
}

TYPED_TEST(TestAEPcmStore, NothingDamagedIsUsed)
{
  const std::string file = this->file;
  ASSERT_TRUE(SaveChoice<TypeParam>(file, Chosen(static_cast<const TypeParam*>(nullptr))));
  const auto whole = this->Bytes(file);
  for (size_t i = 0; i < whole.size(); ++i)
    for (const bool cut : {true, false})
    {
      auto bytes = cut ? whole.substr(0, i) : whole;
      if (!cut)
        bytes[i] ^= 1;
      std::ofstream(file, std::ios::binary) << bytes;
      const auto saved = LoadChoice<TypeParam>(file);
      ASSERT_TRUE(saved.damaged) << i;
      ASSERT_FALSE(saved.choice.filters) << i;
    }
  // The next choice takes its place, and it is kept apart.
  ASSERT_TRUE(SaveChoice<TypeParam>(file, Chosen(static_cast<const TypeParam*>(nullptr))));
  EXPECT_EQ(whole, this->Bytes(file));
  EXPECT_TRUE(fs::exists(file + ".damaged"));
}
} // namespace
#endif
