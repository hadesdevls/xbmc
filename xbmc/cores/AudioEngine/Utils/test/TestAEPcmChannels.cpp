/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Utils/AEPcmChannels.h"

#include <cstdint>
#include <cstring>
#include <vector>

#include <gtest/gtest.h>

using namespace AE::PCM;

namespace
{
// The short audio descriptors of real EDIDs, as the displays give them
// An LG C5 with its sound bar on eARC, on a day when it declared 8 channels of PCM (2026-10-14):
// LPCM 8, E-AC-3 8, AC-3 6, MLP 8
const std::vector<uint8_t> LG_8 = {0x0f, 0x7f, 0x07, 0x57, 0x04, 0x03,
                                   0x15, 0x07, 0x50, 0x67, 0x54, 0x07};
// The same TV on a day when it declared 2 (2026-10-15), and no speaker allocation: LPCM 2, AC-3 6,
// E-AC-3 8
const std::vector<uint8_t> LG_2 = {0x09, 0x57, 0x07, 0x15, 0x07, 0x50, 0x57, 0x04, 0x03};
// Its sound bar, with the PC on the bar's own input: LPCM 2 and 8, MLP, E-AC-3, AC-3, DTS, DTS-HD
const std::vector<uint8_t> BAR = {0x09, 0x7f, 0x07, 0x0f, 0x7f, 0x07, 0x67, 0x54,
                                  0x07, 0x57, 0x04, 0x03, 0x15, 0x07, 0x50, 0x3d,
                                  0x07, 0xc0, 0x5f, 0x7e, 0x03, 0x5f, 0x7e, 0x01};
// A Hisense TV (2026-10-17): LPCM 2, AC-3 6, E-AC-3 8, DTS 6, MLP 8, DTS-HD 8
const std::vector<uint8_t> HISENSE = {0x09, 0x07, 0x07, 0x15, 0x07, 0x50, 0x57, 0x04, 0x01,
                                      0x3d, 0x07, 0xc0, 0x67, 0x04, 0x03, 0x5f, 0x7e, 0x01};
// The descriptors of the ELDs of the reports of 1.0, field by field as /proc/asound/card*/eld#*
// shows them (the third byte of an LPCM descriptor: bit 0 16 bits, bit 1 20, bit 2 24; ALSA shows
// it one bit up):
// - issue #23, a Philips TV on an i5-10310U (2026-11-13): LPCM 2 at 32, 44.1 and 48 kHz of 16 and
//   20 bits ("sad0_bits [0x6] 16 20"), AC-3 6 at 640 kb/s; silent with the 32-bit format
const std::vector<uint8_t> PHILIPS_23 = {0x09, 0x07, 0x03, 0x15, 0x07, 0x50};
// - the user's LG C5 with its own audio (start 32, 2026-11-12): LPCM 2 and 8 at 32 to 192 kHz of
//   16, 20 and 24 bits, MLP 8, E-AC-3 8, AC-3 6, DTS 6, DTS-HD 8 twice (the third byte of MLP,
//   E-AC-3 and DTS-HD is not in /proc: a value of their kind is put there)
const std::vector<uint8_t> LG_C5_32 = {0x09, 0x7f, 0x07, 0x0f, 0x7f, 0x07, 0x67, 0x54,
                                       0x00, 0x57, 0x04, 0x03, 0x15, 0x07, 0x50, 0x3d,
                                       0x07, 0xc0, 0x5f, 0x7e, 0x03, 0x5f, 0x7e, 0x03};
// - an LG UltraGear monitor (start 27, 2026-11-12): LPCM 8 at 32, 44.1 and 48 kHz of 16, 20, 24
const std::vector<uint8_t> ULTRAGEAR = {0x0f, 0x07, 0x07};

unsigned int Max(const std::vector<uint8_t>& sads)
{
  return MaxChannelsOfSads(sads.data(), sads.size() / 3);
}

// An ELD as the HDA HDMI codec has it (version 2), with this monitor name and these descriptors
std::vector<uint8_t> Eld(const char* name, const std::vector<uint8_t>& sads)
{
  const size_t nameLength = std::strlen(name);
  std::vector<uint8_t> eld(20, 0);
  eld[0] = 2 << 3;
  eld[2] = static_cast<uint8_t>((16 + nameLength + sads.size() + 3) / 4);
  eld[4] = static_cast<uint8_t>((3 << 5) | nameLength);
  eld[5] = static_cast<uint8_t>((sads.size() / 3) << 4);
  eld.insert(eld.end(), name, name + nameLength);
  eld.insert(eld.end(), sads.begin(), sads.end());
  return eld;
}

unsigned int MaxOfEld(const std::vector<uint8_t>& eld, size_t length)
{
  return MaxChannelsOfEld(eld.data(), length);
}
} // namespace

TEST(TestAEPcmChannels, TheMostChannelsOfTheLpcmDescriptors)
{
  EXPECT_EQ(8u, Max(LG_8));
  EXPECT_EQ(2u, Max(LG_2)); // not the 8 of its E-AC-3
  EXPECT_EQ(8u, Max(BAR));
  EXPECT_EQ(2u, Max(HISENSE)); // not the 8 of its MLP and DTS-HD
}

TEST(TestAEPcmChannels, BasicAudioWithoutAnLpcmDescriptor)
{
  // AC-3 6 and E-AC-3 8 only: 2 channels of LPCM, which every display with audio takes
  const std::vector<uint8_t> compressed = {0x15, 0x07, 0x50, 0x57, 0x04, 0x03};
  EXPECT_EQ(2u, Max(compressed));
}

TEST(TestAEPcmChannels, NothingKnownWithoutDescriptors)
{
  EXPECT_EQ(0u, MaxChannelsOfSads(nullptr, 3));
  EXPECT_EQ(0u, MaxChannelsOfSads(LG_8.data(), 0));
}

TEST(TestAEPcmChannels, FromAnEld)
{
  EXPECT_EQ(2u, MaxOfEld(Eld("LG TV SSCR2", LG_2), Eld("LG TV SSCR2", LG_2).size()));
  EXPECT_EQ(8u, MaxOfEld(Eld("LG TV SSCR2", LG_8), Eld("LG TV SSCR2", LG_8).size()));
  EXPECT_EQ(2u, MaxOfEld(Eld("HISENSE", HISENSE), Eld("HISENSE", HISENSE).size()));
  // the buffer of the control is larger than the ELD: the bytes after it do not count (here they
  // would be descriptors of 8 channels of LPCM)
  std::vector<uint8_t> padded = Eld("", LG_2);
  padded.resize(256, 0x0f);
  EXPECT_EQ(2u, MaxOfEld(padded, padded.size()));
  // no descriptors: not known
  EXPECT_EQ(0u, MaxOfEld(Eld("TV", {}), Eld("TV", {}).size()));
}

TEST(TestAEPcmChannels, AnEldThatDoesNotHoldItsDescriptors)
{
  const std::vector<uint8_t> eld = Eld("LG TV SSCR2", LG_8);
  // cut in the last descriptor
  EXPECT_EQ(0u, MaxOfEld(eld, eld.size() - 1));
  // shorter than its fixed part
  EXPECT_EQ(0u, MaxOfEld(eld, 19));
  EXPECT_EQ(0u, MaxChannelsOfEld(nullptr, 64));
  // another version
  std::vector<uint8_t> other = eld;
  other[0] = 1 << 3;
  EXPECT_EQ(0u, MaxOfEld(other, other.size()));
  // a monitor name longer than an ELD has
  std::vector<uint8_t> name = eld;
  name[4] = (3 << 5) | 17;
  EXPECT_EQ(0u, MaxOfEld(name, name.size()));
}

TEST(TestAEPcmChannels, TheAudioDataOfADisplayThatIsThere)
{
  DisplayAudio kept;
  EXPECT_EQ(2u, KeepWhileAway({2}, true, kept).pcm);
  EXPECT_EQ(2u, kept.pcm);
  // a display that is there gives what it says, also more, less, or nothing known
  EXPECT_EQ(8u, KeepWhileAway({8}, true, kept).pcm);
  EXPECT_EQ(6u, KeepWhileAway({6}, true, kept).pcm);
  EXPECT_EQ(0u, KeepWhileAway({0}, true, kept).pcm);
  EXPECT_EQ(0u, kept.pcm);
}

TEST(TestAEPcmChannels, TheAudioDataKeptWhileTheDisplayIsAway)
{
  // A start of 2026-10-21 on the integrated graphics: the LG C5 declared PCM
  // in 2 channels, "Number of channels" was 7.1, and a DTS track in 5.1 was decoded. The outputs
  // were listed when Kodi started (the TV there), then in the change of mode to the video and
  // after it stopped, both while the codec had no valid ELD of the TV (its output "none"), and
  // never again. Before: no limit after the second listing, and the sink opened 6 channels for the
  // rest of the film.
  constexpr int L2_0 = 1, L7_1 = 10;
  DisplayAudio kept;
  const unsigned int started = KeepWhileAway({MaxChannelsOfEld(Eld("LG TV SSCR2", LG_2).data(),
                                                                Eld("LG TV SSCR2", LG_2).size())},
                                             true, kept)
                                   .pcm;
  EXPECT_EQ(L2_0, LimitLayout(L7_1, started));
  // the change of mode (01:25:39) and the stop (01:26:49): the output has no audio data
  const unsigned int inTheChange = KeepWhileAway({0}, false, kept).pcm;
  EXPECT_EQ(2u, inTheChange);
  EXPECT_EQ(L2_0, LimitLayout(L7_1, inTheChange));
  const unsigned int afterTheStop = KeepWhileAway({0}, false, kept).pcm;
  EXPECT_EQ(L2_0, LimitLayout(L7_1, afterTheStop));
  // the TV back with its sound bar's audio data (8 channels): those
  EXPECT_EQ(L7_1, LimitLayout(L7_1, KeepWhileAway({8}, true, kept).pcm));
  // and away again: the 8 it had last, not the 2 of before
  EXPECT_EQ(8u, KeepWhileAway({0}, false, kept).pcm);
}

TEST(TestAEPcmChannels, NothingKeptOfAnOutputThatNeverHadAudioData)
{
  // an output whose display never had audio data in this run (a monitor without audio, an output
  // with nothing on it): nothing to keep, no limit, as before
  DisplayAudio kept;
  EXPECT_EQ(0u, KeepWhileAway({0}, false, kept).pcm);
  EXPECT_EQ(0u, KeepWhileAway({0}, false, kept).pcm);
  constexpr int L7_1 = 10;
  EXPECT_EQ(L7_1, LimitLayout(L7_1, KeepWhileAway({0}, false, kept).pcm));
}

TEST(TestAEPcmChannels, TheAudioDataOfTheEldsOfTheReports)
{
  const auto of = [](const std::vector<uint8_t>& sads)
  {
    const std::vector<uint8_t> eld = Eld("TV", sads);
    return DisplayAudioOfEld(eld.data(), eld.size());
  };
  // the LG C5 with its own audio (2026-10-15 and 2026-10-21): PCM 2, AC-3 6, E-AC-3 8 (and the rates
  // of LPCM, as the bits of SAD_RATES)
  EXPECT_TRUE((of(LG_2) == DisplayAudio{2, 6, 8, 24, 0x57}));
  // the same TV with its sound bar's audio data, and the bar
  EXPECT_TRUE((of(LG_8) == DisplayAudio{8, 6, 8, 24, 0x7f}));
  EXPECT_TRUE((of(BAR) == DisplayAudio{8, 6, 8, 24, 0x7f}));
  EXPECT_TRUE((of(HISENSE) == DisplayAudio{2, 6, 8, 24, 0x07}));
  // PCM only (a monitor): no Dolby
  EXPECT_TRUE((of({0x09, 0x07, 0x07}) == DisplayAudio{2, 0, 0, 24, 0x07}));
  // the Philips TV of issue #23: 16 and 20 bits
  EXPECT_TRUE((of(PHILIPS_23) == DisplayAudio{2, 6, 0, 20, 0x07}));
  // an ELD of another version: nothing
  std::vector<uint8_t> other = Eld("TV", LG_2);
  other[0] = 1 << 3;
  EXPECT_TRUE((DisplayAudioOfEld(other.data(), other.size()) == DisplayAudio{}));
  // (the PCM of an ELD is what MaxChannelsOfEld() gives)
  const std::vector<uint8_t> eld = Eld("LG TV SSCR2", LG_2);
  EXPECT_EQ(MaxChannelsOfEld(eld.data(), eld.size()), DisplayAudioOfEld(eld.data(), eld.size()).pcm);
}

namespace
{
constexpr int L2_0 = 1, L5_1 = 8, L7_1 = 10;

// the PC of the user on 2026-10-21: "Number of channels" 7.1, passthrough of Dolby Digital and
// Dolby Digital Plus on, the TV with its own audio data
StereoDisplayCase TheCase(const DisplayAudio& display = {2, 6, 8})
{
  StereoDisplayCase c;
  c.enabled = true;
  c.setting = L7_1;
  c.limited = LimitLayout(L7_1, display.pcm);
  c.passthrough = true;
  c.ac3Passthrough = true;
  c.eac3Passthrough = true;
  c.display = display;
  return c;
}

bool Is(const DolbyChoice& choice, DolbyEncode encode, DolbyWhy why)
{
  return choice.encode == encode && choice.why == why;
}
} // namespace

TEST(TestAEPcmChannels, SurroundAsDolbyForADisplayOfStereoPcm)
{
  // Dolby Digital Plus, which the TV declares in 8 channels
  EXPECT_TRUE(Is(DolbyForStereoDisplay(TheCase(), true, true), DolbyEncode::EAC3, DolbyWhy::ENCODED));
  // its passthrough off: Dolby Digital
  StereoDisplayCase c = TheCase();
  c.eac3Passthrough = false;
  EXPECT_TRUE(Is(DolbyForStereoDisplay(c, true, true), DolbyEncode::AC3, DolbyWhy::ENCODED));
  // a display that declares Dolby Digital only
  EXPECT_TRUE(Is(DolbyForStereoDisplay(TheCase({2, 6, 0}), true, true), DolbyEncode::AC3,
                 DolbyWhy::ENCODED));
  // or Dolby Digital Plus only
  EXPECT_TRUE(Is(DolbyForStereoDisplay(TheCase({2, 0, 8}), true, true), DolbyEncode::EAC3,
                 DolbyWhy::ENCODED));
  // the Hisense of a report, and any setting above 2.0
  EXPECT_TRUE(Is(DolbyForStereoDisplay(TheCase({2, 6, 8}), true, true), DolbyEncode::EAC3,
                 DolbyWhy::ENCODED));
  c = TheCase();
  c.setting = L5_1;
  c.limited = LimitLayout(L5_1, 2);
  EXPECT_TRUE(Is(DolbyForStereoDisplay(c, true, true), DolbyEncode::EAC3, DolbyWhy::ENCODED));
}

TEST(TestAEPcmChannels, SurroundAsDolbyFailsClosed)
{
  // an encoder that does not open: the other one, else stereo
  EXPECT_TRUE(Is(DolbyForStereoDisplay(TheCase(), false, true), DolbyEncode::AC3, DolbyWhy::ENCODED));
  EXPECT_TRUE(Is(DolbyForStereoDisplay(TheCase(), false, false), DolbyEncode::NONE,
                 DolbyWhy::NO_ENCODER));
  EXPECT_TRUE(Is(DolbyForStereoDisplay(TheCase({2, 6, 0}), true, false), DolbyEncode::NONE,
                 DolbyWhy::NO_ENCODER));
  // the setting off
  StereoDisplayCase c = TheCase();
  c.enabled = false;
  EXPECT_TRUE(Is(DolbyForStereoDisplay(c, true, true), DolbyEncode::NONE, DolbyWhy::SETTING_OFF));
  // passthrough, or Dolby Digital passthrough, off
  c = TheCase();
  c.passthrough = false;
  EXPECT_TRUE(Is(DolbyForStereoDisplay(c, true, true), DolbyEncode::NONE, DolbyWhy::NO_PASSTHROUGH));
  c = TheCase();
  c.ac3Passthrough = false;
  EXPECT_TRUE(Is(DolbyForStereoDisplay(c, true, true), DolbyEncode::NONE, DolbyWhy::NO_PASSTHROUGH));
  // no Dolby in more than 2 channels: a monitor of PCM only, Dolby Digital in 2 channels, or
  // Dolby Digital Plus with its passthrough off and no Dolby Digital
  EXPECT_TRUE(Is(DolbyForStereoDisplay(TheCase({2, 0, 0}), true, true), DolbyEncode::NONE,
                 DolbyWhy::NO_DOLBY));
  EXPECT_TRUE(Is(DolbyForStereoDisplay(TheCase({2, 2, 2}), true, true), DolbyEncode::NONE,
                 DolbyWhy::NO_DOLBY));
  c = TheCase({2, 0, 8});
  c.eac3Passthrough = false;
  EXPECT_TRUE(Is(DolbyForStereoDisplay(c, true, true), DolbyEncode::NONE, DolbyWhy::NO_DOLBY));
}

TEST(TestAEPcmChannels, SurroundAsDolbyOnlyWhereTheOutputTakesIt)
{
  // An HDMI output whose rates the driver limits to those of a display that declares PCM up to
  // 48 kHz and Dolby Digital Plus: E-AC-3, packed at 192 kHz, would not open, and the engine would
  // retry with no sound. Kodi's own transcode asks the output first and takes AC-3: so does this.
  StereoDisplayCase c = TheCase();
  c.eac3OutputTakes = false;
  EXPECT_TRUE(Is(DolbyForStereoDisplay(c, true, true), DolbyEncode::AC3, DolbyWhy::ENCODED));
  // an output that takes neither: stereo
  c.ac3OutputTakes = false;
  EXPECT_TRUE(Is(DolbyForStereoDisplay(c, true, true), DolbyEncode::NONE, DolbyWhy::NO_OUTPUT));
  // one that takes Dolby Digital Plus only, for a display of Dolby Digital Plus only
  c = TheCase({2, 0, 8});
  c.ac3OutputTakes = false;
  EXPECT_TRUE(Is(DolbyForStereoDisplay(c, true, true), DolbyEncode::EAC3, DolbyWhy::ENCODED));
  // a display that declares no Dolby: that is said first, whatever the output takes
  c = TheCase({2, 0, 0});
  c.eac3OutputTakes = false;
  c.ac3OutputTakes = false;
  EXPECT_TRUE(Is(DolbyForStereoDisplay(c, true, true), DolbyEncode::NONE, DolbyWhy::NO_DOLBY));
}

TEST(TestAEPcmChannels, KodisOwnTranscodeOnlyAtTwoChannels)
{
  // "Enable Dolby Digital transcoding" left on from an earlier 2.0, hidden at 7.1: Kodi never acted
  // on it there, and with the channels limited to the display it does not either
  EXPECT_FALSE(KodiTranscodeCounts(L7_1, true));
  EXPECT_FALSE(KodiTranscodeCounts(L5_1, true));
  // at 2.0 (and for S/PDIF, taken as 2.0), and in mono, as in Kodi
  EXPECT_TRUE(KodiTranscodeCounts(L2_0, true));
  EXPECT_TRUE(KodiTranscodeCounts(0, true));
  EXPECT_FALSE(KodiTranscodeCounts(L2_0, false));
  // a value that is no layout: no
  EXPECT_FALSE(KodiTranscodeCounts(42, true));
}

TEST(TestAEPcmChannels, NothingChangesWhereTheDisplayTakesTheChannels)
{
  // the TV with its sound bar's audio data (PCM in 8), the bar, a display of 5.1 PCM: PCM
  EXPECT_TRUE(Is(DolbyForStereoDisplay(TheCase({8, 6, 8}), true, true), DolbyEncode::NONE,
                 DolbyWhy::NOT_THE_CASE));
  StereoDisplayCase c = TheCase({6, 6, 8});
  EXPECT_EQ(L5_1, c.limited);
  EXPECT_TRUE(Is(DolbyForStereoDisplay(c, true, true), DolbyEncode::NONE, DolbyWhy::NOT_THE_CASE));
  // "Number of channels" at 2.0: "Enable Dolby Digital transcoding" is the setting, as in Kodi
  c = TheCase();
  c.setting = L2_0;
  c.limited = L2_0;
  EXPECT_TRUE(Is(DolbyForStereoDisplay(c, true, true), DolbyEncode::NONE, DolbyWhy::NOT_THE_CASE));
  // the limit off (or not known): PCM in the channels of the setting
  c = TheCase();
  c.limited = L7_1;
  EXPECT_TRUE(Is(DolbyForStereoDisplay(c, true, true), DolbyEncode::NONE, DolbyWhy::NOT_THE_CASE));
  EXPECT_TRUE(Is(DolbyForStereoDisplay(TheCase({0, 0, 0}), true, true), DolbyEncode::NONE,
                 DolbyWhy::NOT_THE_CASE));
  // a limited value that is no layout: not taken for stereo
  c = TheCase();
  c.limited = 42;
  EXPECT_TRUE(Is(DolbyForStereoDisplay(c, true, true), DolbyEncode::NONE, DolbyWhy::NOT_THE_CASE));
}

TEST(TestAEPcmChannels, SurroundAsDolbyThroughAChangeOfMode)
{
  // the start of 2026-10-21 again: the audio data kept while the TV has none give the same choice
  DisplayAudio kept;
  const std::vector<uint8_t> eld = Eld("LG TV SSCR2", LG_2);
  KeepWhileAway(DisplayAudioOfEld(eld.data(), eld.size()), true, kept);
  const DisplayAudio inTheChange = KeepWhileAway({}, false, kept);
  EXPECT_TRUE(Is(DolbyForStereoDisplay(TheCase(inTheChange), true, true), DolbyEncode::EAC3,
                 DolbyWhy::ENCODED));
}

TEST(TestAEPcmChannels, TheMostBitsOfTheLpcmDescriptors)
{
  EXPECT_EQ(20u, MaxBitsOfSads(PHILIPS_23.data(), PHILIPS_23.size() / 3));
  EXPECT_EQ(24u, MaxBitsOfSads(LG_C5_32.data(), LG_C5_32.size() / 3));
  EXPECT_EQ(24u, MaxBitsOfSads(ULTRAGEAR.data(), ULTRAGEAR.size() / 3));
  EXPECT_EQ(24u, MaxBitsOfSads(LG_2.data(), LG_2.size() / 3));
  // 16 bits only, and no LPCM descriptor (basic audio): 16, which the codec offers alone then
  const std::vector<uint8_t> only16 = {0x09, 0x07, 0x01, 0x15, 0x07, 0x50};
  EXPECT_EQ(16u, MaxBitsOfSads(only16.data(), 2));
  const std::vector<uint8_t> compressed = {0x15, 0x07, 0x50, 0x57, 0x04, 0x03};
  EXPECT_EQ(16u, MaxBitsOfSads(compressed.data(), 2));
  // the third byte of a descriptor of another format is not a sample size (an AC-3 of 640 kb/s
  // has 0x50 there): not counted
  const std::vector<uint8_t> ac3After16 = {0x09, 0x07, 0x01, 0x15, 0x07, 0x54};
  EXPECT_EQ(16u, MaxBitsOfSads(ac3After16.data(), 2));
  // the most of several LPCM descriptors
  const std::vector<uint8_t> two = {0x09, 0x07, 0x03, 0x0f, 0x07, 0x07};
  EXPECT_EQ(24u, MaxBitsOfSads(two.data(), 2));
  // not known
  EXPECT_EQ(0u, MaxBitsOfSads(nullptr, 2));
  EXPECT_EQ(0u, MaxBitsOfSads(PHILIPS_23.data(), 0));
  const std::vector<uint8_t> none = Eld("TV", {});
  EXPECT_EQ(0u, DisplayAudioOfEld(none.data(), none.size()).pcmBits);
}

TEST(TestAEPcmChannels, PcmIn16BitsOnlyForADisplayOfFewerThan24)
{
  // issue #23: the Philips TV (16 and 20 bits) gets 16
  const std::vector<uint8_t> philips = Eld("PHILIPS FTV", PHILIPS_23);
  EXPECT_TRUE(PcmIn16Bits(DisplayAudioOfEld(philips.data(), philips.size()).pcmBits));
  // the LG C5 and every other display of the reports, which declare 24, as before
  for (const auto& sads : {LG_C5_32, ULTRAGEAR, LG_2, LG_8, BAR, HISENSE})
  {
    const std::vector<uint8_t> eld = Eld("TV", sads);
    EXPECT_FALSE(PcmIn16Bits(DisplayAudioOfEld(eld.data(), eld.size()).pcmBits));
  }
  // 16 only: 16 (the codec offers nothing else then); not known: as before
  EXPECT_TRUE(PcmIn16Bits(16));
  EXPECT_FALSE(PcmIn16Bits(0));
  EXPECT_FALSE(PcmIn16Bits(24));
}

TEST(TestAEPcmChannels, TheFormatsOfferedToADisplay)
{
  // the bits of CAEUtil::DataFormatToBits(): U8 8, S16 16, S24 in 3 or 4 bytes 24, S32 and float 32
  for (const unsigned int display : {0u, 24u})
  {
    for (const unsigned int format : {8u, 16u, 24u, 32u})
      EXPECT_TRUE(FormatFitsDisplay(format, display)) << format << " to " << display;
  }
  for (const unsigned int display : {16u, 20u})
  {
    EXPECT_TRUE(FormatFitsDisplay(8, display));
    EXPECT_TRUE(FormatFitsDisplay(16, display));
    EXPECT_FALSE(FormatFitsDisplay(24, display));
    EXPECT_FALSE(FormatFitsDisplay(32, display));
  }
}

TEST(TestAEPcmChannels, TheBitsKeptWhileTheDisplayIsAway)
{
  // the bits go with the rest of the audio data through a change of display mode
  DisplayAudio kept;
  const std::vector<uint8_t> eld = Eld("PHILIPS FTV", PHILIPS_23);
  KeepWhileAway(DisplayAudioOfEld(eld.data(), eld.size()), true, kept);
  EXPECT_TRUE(PcmIn16Bits(KeepWhileAway({}, false, kept).pcmBits));
  const std::vector<uint8_t> lg = Eld("LG TV SSCR2", LG_C5_32);
  EXPECT_FALSE(
      PcmIn16Bits(KeepWhileAway(DisplayAudioOfEld(lg.data(), lg.size()), true, kept).pcmBits));
}

TEST(TestAEPcmChannels, TheRatesOfTheLpcmDescriptors)
{
  // the Hisense TV: LPCM at 32, 44.1 and 48 kHz; its MLP (48 kHz) and DTS-HD (44.1 to 192 kHz),
  // which the HDA HDMI codec offers to PCM too, are not counted
  EXPECT_EQ(0x07u, PcmRatesOfSads(HISENSE.data(), HISENSE.size() / 3));
  // the LG C5: LPCM at 32 to 192 kHz
  EXPECT_EQ(0x7fu, PcmRatesOfSads(LG_C5_32.data(), LG_C5_32.size() / 3));
  EXPECT_EQ(0x7fu, PcmRatesOfSads(LG_8.data(), LG_8.size() / 3));
  // the same TV declaring 2 channels: 32, 44.1, 48, 96 and 192 kHz
  EXPECT_EQ(0x57u, PcmRatesOfSads(LG_2.data(), LG_2.size() / 3));
  // no LPCM descriptor: basic audio, 32, 44.1 and 48 kHz
  const std::vector<uint8_t> compressed = {0x15, 0x07, 0x50, 0x57, 0x7f, 0x03};
  EXPECT_EQ(BASIC_AUDIO_RATES, PcmRatesOfSads(compressed.data(), 2));
  // an LPCM descriptor of 96 kHz alone still has basic audio
  const std::vector<uint8_t> only96 = {0x09, 0x10, 0x07};
  EXPECT_EQ(0x17u, PcmRatesOfSads(only96.data(), 1));
  // the reserved bit 7 is not a rate
  const std::vector<uint8_t> reserved = {0x09, 0x87, 0x07};
  EXPECT_EQ(0x07u, PcmRatesOfSads(reserved.data(), 1));
  // not known
  EXPECT_EQ(0u, PcmRatesOfSads(nullptr, 2));
  EXPECT_EQ(0u, PcmRatesOfSads(HISENSE.data(), 0));
  const std::vector<uint8_t> none = Eld("TV", {});
  EXPECT_EQ(0u, DisplayAudioOfEld(none.data(), none.size()).pcmRates);
  const std::vector<uint8_t> hisense = Eld("HISENSE", HISENSE);
  EXPECT_EQ(0x07u, DisplayAudioOfEld(hisense.data(), hisense.size()).pcmRates);
}

TEST(TestAEPcmChannels, PcmAtARateThatTheDisplayDeclares)
{
  // the Hisense TV: 32, 44.1 and 48 kHz
  constexpr unsigned int hisense = 0x07;
  EXPECT_EQ(48000u, PcmRateForDisplay(96000, hisense));
  EXPECT_EQ(48000u, PcmRateForDisplay(192000, hisense));
  EXPECT_EQ(48000u, PcmRateForDisplay(88200, hisense));
  EXPECT_EQ(48000u, PcmRateForDisplay(176400, hisense));
  EXPECT_EQ(44100u, PcmRateForDisplay(44100, hisense));
  EXPECT_EQ(48000u, PcmRateForDisplay(48000, hisense));
  EXPECT_EQ(32000u, PcmRateForDisplay(32000, hisense));
  // below the rates it declares: the lowest, as the device picked among them before
  EXPECT_EQ(32000u, PcmRateForDisplay(22050, hisense));
  EXPECT_EQ(32000u, PcmRateForDisplay(8000, hisense));
  // 32, 44.1, 48, 96 and 192 kHz: the nearest
  constexpr unsigned int lg2 = 0x57;
  EXPECT_EQ(96000u, PcmRateForDisplay(88200, lg2));
  EXPECT_EQ(192000u, PcmRateForDisplay(176400, lg2));
  EXPECT_EQ(96000u, PcmRateForDisplay(96000, lg2));
  EXPECT_EQ(192000u, PcmRateForDisplay(384000, lg2));
  // of two as near, the lower
  EXPECT_EQ(44100u, PcmRateForDisplay(46050, 0x06));
  // every rate declared: as it is
  for (const unsigned int rate : SAD_RATES)
    EXPECT_EQ(rate, PcmRateForDisplay(rate, 0x7f));
  // not known: as it is
  EXPECT_EQ(96000u, PcmRateForDisplay(96000, 0));
  EXPECT_EQ(0u, PcmRateForDisplay(0, hisense));
}

TEST(TestAEPcmChannels, ProfilesKeepTheThreeFieldsOfEachDescriptorTogether)
{
  // Vary every rate mask and each channel count. The other LPCM descriptor
  // can provide the missing rate or depth, but only up to its own maximum.
  constexpr unsigned int offered[]{32000, 44100, 48000, 96000, 176400, 192000, 384000};
  constexpr unsigned int linkMask = 0x77; // no 88.2 kHz
  constexpr PcmOutput fallback{0x7f, false};
  for (unsigned int limit = 1; limit <= 8; ++limit)
  {
    for (unsigned int mask = 0; mask < 128; ++mask)
    {
      for (unsigned int sizes = 0; sizes < 8; ++sizes)
      {
        const auto tag = static_cast<uint8_t>(0x08 | (limit - 1));
        const auto rates = static_cast<uint8_t>(mask);
        const auto depth = static_cast<uint8_t>(sizes);
        const auto first = Eld("AVR", {tag, rates, depth, 0x0f, 4, 1, 0x09, 0x78, 5, 0x57, 0x7f, 7});
        const auto last = Eld("AVR", {0x57, 0x7f, 7, 0x09, 0x78, 5, 0x0f, 4, 1, tag, rates, depth});
        const auto modes = PcmProfilesOfEld(first.data(), first.size(), offered);
        ASSERT_TRUE(modes == PcmProfilesOfEld(last.data(), last.size(), offered));
        for (unsigned int ch = 1; ch <= 8; ++ch)
        {
          const unsigned int wide =
              ((ch <= 2 ? 0x7f : 0) | (ch <= limit && (sizes & 4) ? mask : 0)) & linkMask;
          const unsigned int narrow =
              ((ch <= 2 ? 0x7f : 4) | (ch <= limit && (sizes & 1) ? mask : 0)) & linkMask;
          const auto choice = modes.ForChannels(ch, fallback);
          ASSERT_EQ(wide == 0, choice.in16Bits);
          ASSERT_EQ(wide ? wide : narrow, choice.rates);
          ASSERT_EQ(narrow, modes.ForChannels(ch, {0, true}).rates);
        }
      }
    }
  }
}

TEST(TestAEPcmChannels, StereoKeepsTheRatesOfBasicAudio)
{
  // LPCM of 24 bits at 48 kHz alone, for eight channels
  const auto eld = Eld("TV", {0x0f, 0x04, 0x07});
  const auto modes = PcmProfilesOfEld(eld.data(), eld.size(), {});
  const auto stereo = modes.ForChannels(2, {});
  EXPECT_FALSE(stereo.in16Bits);
  EXPECT_EQ(44100u, PcmRateForDisplay(44100, stereo.rates));
  EXPECT_EQ(48000u, PcmRateForDisplay(96000, stereo.rates));
  // Basic audio promises nothing for more channels.
  const auto surround = modes.ForChannels(6, {});
  EXPECT_FALSE(surround.in16Bits);
  EXPECT_EQ(48000u, PcmRateForDisplay(44100, surround.rates));
}

TEST(TestAEPcmChannels, ProfilesKeepOnlyValidDeviceData)
{
  constexpr PcmOutput previous{0x17, false};
  auto eld = Eld("TV", {0x0f, 0x04, 7, 0x09, 0x7f, 7});
  const auto normal = PcmProfilesOfEld(eld.data(), eld.size(), {});
  EXPECT_EQ(4u, normal.ForChannels(6, previous).rates);
  EXPECT_EQ(0x7fu, normal.ForChannels(2, previous).rates);
  EXPECT_EQ(previous.rates, normal.ForChannels(0, previous).rates);
  EXPECT_EQ(previous.rates, normal.ForChannels(9, previous).rates);
  EXPECT_TRUE(PcmProfilesOfEld(nullptr, 128, {}) == PcmProfiles{});
  for (size_t n = 0; n < eld.size(); ++n)
    EXPECT_TRUE(PcmProfilesOfEld(eld.data(), n, {}) == PcmProfiles{});
  eld[2] = 5; // the control still holds both descriptors beyond the declared baseline
  EXPECT_TRUE(PcmProfilesOfEld(eld.data(), eld.size(), {}) == PcmProfiles{});
  const auto foreign = Eld("TV", {0x15, 0x7f, 7, 0x8f, 0x7f, 7, 0x09, 0x80, 7});
  EXPECT_TRUE(PcmProfilesOfEld(foreign.data(), foreign.size(), {}) == PcmProfiles{});
}

TEST(TestAEPcmChannels, KeepProfilesUntilTheNextValidListing)
{
  DisplayAudio kept;
  DisplayAudio now{8, 0, 0, 24, 0x7f};
  const auto restricted = Eld("AVR", {0x0f, 0x07, 0x01, 0x09, 0x7f, 0x07});
  now.pcmProfiles = PcmProfilesOfEld(restricted.data(), restricted.size(), {});
  KeepWhileAway(now, true, kept);
  const auto gap = KeepWhileAway({}, false, kept);
  const auto mix = gap.pcmProfiles.ForChannels(6, {});
  EXPECT_TRUE(mix.in16Bits);
  EXPECT_EQ(0x07u, mix.rates);
  const auto full = Eld("AVR", LG_8);
  now.pcmProfiles = PcmProfilesOfEld(full.data(), full.size(), {});
  EXPECT_FALSE(now == gap);
  const auto back = KeepWhileAway(now, true, kept);
  EXPECT_FALSE(back.pcmProfiles.ForChannels(6, {}).in16Bits);
  EXPECT_EQ(0x7fu, back.pcmProfiles.ForChannels(6, {}).rates);
}

TEST(TestAEPcmChannels, TheRatesKeptWhileTheDisplayIsAway)
{
  DisplayAudio kept;
  const std::vector<uint8_t> eld = Eld("HISENSE", HISENSE);
  KeepWhileAway(DisplayAudioOfEld(eld.data(), eld.size()), true, kept);
  EXPECT_EQ(0x07u, KeepWhileAway({}, false, kept).pcmRates);
}

TEST(TestAEPcmChannels, ChannelsOfTheLayouts)
{
  const unsigned int channels[] = {1, 2, 3, 3, 4, 4, 5, 5, 6, 7, 8};
  for (int layout = 0; layout <= 10; ++layout)
    EXPECT_EQ(channels[layout], ChannelsOfLayout(layout)) << "layout " << layout;
  EXPECT_EQ(0u, ChannelsOfLayout(-1));
  EXPECT_EQ(0u, ChannelsOfLayout(11));
}

TEST(TestAEPcmChannels, TheSettingLimitedToTheDisplay)
{
  constexpr int L1_0 = 0, L2_0 = 1, L4_0 = 5, L5_1 = 8, L7_0 = 9, L7_1 = 10;
  // a display of 2 channels: 2.0, as with the setting at 2.0
  EXPECT_EQ(L2_0, LimitLayout(L7_1, 2));
  EXPECT_EQ(L2_0, LimitLayout(L5_1, 2));
  // 6: 5.1; 8 and more: the setting
  EXPECT_EQ(L5_1, LimitLayout(L7_1, 6));
  EXPECT_EQ(L7_1, LimitLayout(L7_1, 8));
  EXPECT_EQ(L5_1, LimitLayout(L5_1, 8));
  // 7: 7.0
  EXPECT_EQ(L7_0, LimitLayout(L7_1, 7));
  // 4: 4.0, the nearest layout below 5.1 of 4 channels
  EXPECT_EQ(L4_0, LimitLayout(L5_1, 4));
  // 1: mono
  EXPECT_EQ(L1_0, LimitLayout(L7_1, 1));
  // a setting that fits stays, also below what the display takes
  EXPECT_EQ(L2_0, LimitLayout(L2_0, 8));
  EXPECT_EQ(L2_0, LimitLayout(L2_0, 2));
  // not known: the setting
  EXPECT_EQ(L7_1, LimitLayout(L7_1, 0));
  // a value that is no layout: as it is
  EXPECT_EQ(42, LimitLayout(42, 2));
}
