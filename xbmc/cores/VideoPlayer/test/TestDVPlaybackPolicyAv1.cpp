/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// Hades: AV1 Dolby Vision (profile 10) is given what profile 8 has: 10.1 as 8.1, 10.4 as 8.4,
// 10.0 as before (as profile 5)

#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "cores/VideoPlayer/DVDStreamInfo.h"

#include <gtest/gtest.h>

using namespace DVBRIDGE;

namespace
{
constexpr OutputChoice CHOICES[] = {
    OutputChoice::AUTOMATIC,    OutputChoice::HDR10,     OutputChoice::KODI, OutputChoice::MEASURED,
    OutputChoice::DOLBY_VISION, OutputChoice::HDR10PLUS, OutputChoice::SDR};
constexpr ConversionSetting SETTINGS[] = {
    ConversionSetting::NEEDED, ConversionSetting::ALSO_ENHANCEMENT, ConversionSetting::NEVER,
    ConversionSetting::NO_PICTURE_ONLY, ConversionSetting::EVERY};
constexpr bool BOOLS[] = {false, true};

// the profile 10 of each profile 8 (and 5, whose AV1 twin is 10.0)
struct Twin
{
  int profile8, compatibility8, profile10, compatibility10;
};
constexpr Twin TWINS[] = {{8, 1, 10, 1}, {8, 4, 10, 4}, {8, 2, 10, 2}, {5, 0, 10, 0}};
} // namespace

TEST(TestDVPlaybackPolicyAv1, BaseLayer)
{
  EXPECT_TRUE(BaseLayerIsHdr10(10, 1));
  EXPECT_TRUE(BaseLayerIsHdr10(8, 1));
  EXPECT_TRUE(BaseLayerIsHdr10(7, 6));
  for (const auto& [profile, compatibility] :
       {std::pair{10, 0}, {10, 2}, {10, 4}, {8, 2}, {8, 4}, {5, 0}, {7, 1}, {9, 1}, {20, 1}})
    EXPECT_FALSE(BaseLayerIsHdr10(profile, compatibility)) << profile << "." << compatibility;
  EXPECT_EQ(BASE_LAYER_HLG, BaseLayerTransferOf(10, 4));
  EXPECT_EQ(BASE_LAYER_PQ, BaseLayerTransferOf(10, 1));
  EXPECT_TRUE(BaseLayerIsNoPicture(10, 0));
  EXPECT_FALSE(BaseLayerIsNoPicture(10, 1));
}

TEST(TestDVPlaybackPolicyAv1, ChoicesAsProfile8)
{
  for (const Twin& t : TWINS)
    for (const OutputChoice choice : CHOICES)
    {
      EXPECT_EQ(OutputChoiceOffered(choice, t.profile8, t.compatibility8),
                OutputChoiceOffered(choice, t.profile10, t.compatibility10))
          << t.profile10 << "." << t.compatibility10;
      for (const bool dual : BOOLS)
        EXPECT_EQ(
            ChoiceOffered(choice, ChoiceSource::DOLBY_VISION, t.profile8, t.compatibility8, dual),
            ChoiceOffered(choice, ChoiceSource::DOLBY_VISION, t.profile10, t.compatibility10, dual))
            << t.profile10 << "." << t.compatibility10;
      for (const bool own : BOOLS)
        EXPECT_EQ(MeasuredInPlaceOfOwn(choice, t.profile8, t.compatibility8, own),
                  MeasuredInPlaceOfOwn(choice, t.profile10, t.compatibility10, own));
    }
  // what that is
  EXPECT_TRUE(OutputChoiceOffered(OutputChoice::MEASURED, 10, 1));
  EXPECT_FALSE(OutputChoiceOffered(OutputChoice::MEASURED, 10, 4));
  EXPECT_FALSE(OutputChoiceOffered(OutputChoice::KODI, 10, 0));
  EXPECT_TRUE(ChoiceOffered(OutputChoice::HDR10PLUS, ChoiceSource::DOLBY_VISION, 10, 1, true));
  EXPECT_FALSE(ChoiceOffered(OutputChoice::HDR10PLUS, ChoiceSource::DOLBY_VISION, 10, 1, false));
  EXPECT_TRUE(MeasuredInPlaceOfOwn(OutputChoice::MEASURED, 10, 1, true));
  EXPECT_FALSE(MeasuredInPlaceOfOwn(OutputChoice::MEASURED, 10, 1, false));
}

TEST(TestDVPlaybackPolicyAv1, DualAsProfile8)
{
  for (const Twin& t : TWINS)
    for (const OutputChoice choice : CHOICES)
      for (const int setting : {0, 1})
        for (const bool nativeDV : BOOLS)
          for (const bool hdr10Plus : BOOLS)
            for (const bool rebuilt : BOOLS)
              for (const bool mapped : BOOLS)
                EXPECT_EQ(DualVerdictOf(setting, choice, t.profile8, t.compatibility8, nativeDV,
                                        hdr10Plus, rebuilt, mapped),
                          DualVerdictOf(setting, choice, t.profile10, t.compatibility10, nativeDV,
                                        hdr10Plus, rebuilt, mapped))
                    << t.profile10 << "." << t.compatibility10;
  // a display with HDR10+ and no native Dolby Vision: its own HDR10+ with its base layer
  EXPECT_EQ(DualVerdict::BASE_LAYER_HDR10PLUS,
            DualVerdictOf(0, OutputChoice::AUTOMATIC, 10, 1, false, true, false, false));
  EXPECT_EQ(DualVerdict::BASE_LAYER,
            DualVerdictOf(0, OutputChoice::AUTOMATIC, 10, 0, true, true, false, false));
}

TEST(TestDVPlaybackPolicyAv1, ConversionAsProfile8)
{
  for (const Twin& t : TWINS)
    for (const OutputChoice choice : CHOICES)
      for (const ConversionSetting setting : SETTINGS)
        for (const bool hdr10Output : BOOLS)
          for (const bool sdrOutput : BOOLS)
            for (const bool reference : BOOLS)
              for (const bool hdr10Plus : BOOLS)
                for (const bool software : BOOLS)
                  EXPECT_EQ(ConversionTargetOf(hdr10Output, sdrOutput, setting, reference, choice,
                                               t.profile8, t.compatibility8, false, software, false,
                                               false, hdr10Plus),
                            ConversionTargetOf(hdr10Output, sdrOutput, setting, reference, choice,
                                               t.profile10, t.compatibility10, false, software,
                                               false, false, hdr10Plus))
                      << t.profile10 << "." << t.compatibility10;
  for (const Twin& t : TWINS)
    for (const ConversionSetting setting : SETTINGS)
      for (const bool hdr10Plus : BOOLS)
        EXPECT_EQ(ConversionEligibleForHDR10Plus(hdr10Plus, setting, t.profile8, t.compatibility8,
                                                 false, false, false, false),
                  ConversionEligibleForHDR10Plus(hdr10Plus, setting, t.profile10, t.compatibility10,
                                                 false, false, false, false));
  EXPECT_TRUE(ConversionEligibleForHDR10Plus(true, ConversionSetting::NEEDED, 10, 1, false, false,
                                             false, false));
  // (profile 7 follows the setting of its enhancement layer, as before)
  EXPECT_FALSE(ConversionEligibleForHDR10Plus(true, ConversionSetting::NEEDED, 7, 6, false, false,
                                              false, false));
  for (const Twin& t : TWINS)
    for (const OutputChoice choice : CHOICES)
      for (const bool reference : BOOLS)
        EXPECT_EQ(SdrConversionEligible(choice, t.profile8, t.compatibility8, reference, false,
                                        false, false),
                  SdrConversionEligible(choice, t.profile10, t.compatibility10, reference, false,
                                        false, false));
  EXPECT_TRUE(SdrConversionEligible(OutputChoice::AUTOMATIC, 10, 1, true, false, false, false));
}

TEST(TestDVPlaybackPolicyAv1, StreamInfoBaseLayer)
{
  CDVDStreamInfo stream;
  for (const Twin& t : TWINS)
  {
    stream.dovi.dv_profile = static_cast<uint8_t>(t.profile8);
    stream.dovi.dv_bl_signal_compatibility_id = static_cast<uint8_t>(t.compatibility8);
    const bool hdr10 = stream.HasHDR10DolbyVisionBaseLayer();
    const bool hlg = stream.HasHLGDolbyVisionBaseLayer();
    stream.dovi.dv_profile = static_cast<uint8_t>(t.profile10);
    stream.dovi.dv_bl_signal_compatibility_id = static_cast<uint8_t>(t.compatibility10);
    EXPECT_EQ(hdr10, stream.HasHDR10DolbyVisionBaseLayer()) << t.profile10;
    EXPECT_EQ(hlg, stream.HasHLGDolbyVisionBaseLayer()) << t.profile10;
  }
  stream.dovi.dv_profile = 10;
  stream.dovi.dv_bl_signal_compatibility_id = 1;
  EXPECT_TRUE(stream.HasHDR10DolbyVisionBaseLayer());
  stream.dovi.dv_bl_signal_compatibility_id = 4;
  EXPECT_TRUE(stream.HasHLGDolbyVisionBaseLayer());
  EXPECT_FALSE(stream.HasHDR10DolbyVisionBaseLayer());
}
