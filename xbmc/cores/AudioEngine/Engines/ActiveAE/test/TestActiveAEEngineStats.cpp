/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/AudioEngine/Engines/ActiveAE/ActiveAE.h"

#include <list>

#include <gtest/gtest.h>

using namespace ActiveAE;

namespace
{
// the delay as the engine has it now, in ms
double DelayMs(CEngineStats& stats)
{
  AEDelayStatus status;
  stats.GetDelay(status);
  return status.GetDelay() * 1000;
}

AEDelayStatus Device(double ms)
{
  AEDelayStatus status;
  status.SetDelay(ms / 1000);
  return status;
}

void Ac3(CEngineStats& stats)
{
  stats.Reset(48000, false);
  AEAudioFormat format;
  format.m_dataFormat = AE_FMT_S16NE;
  format.m_sampleRate = 48000;
  format.m_streamInfo.m_type = CAEStreamInfo::STREAM_TYPE_AC3;
  format.m_streamInfo.m_sampleRate = 48000;
  format.m_streamInfo.m_repeat = 1;
  stats.SetCurrentSinkFormat(format);
}

// (a test takes well under this, and the delay goes down as time passes)
constexpr double SLACK_MS = 5;
} // namespace

// The sink's own sound is in the delay while it is written, and no more once the device has it
TEST(TestActiveAEEngineStats, OwnSoundBeingWritten)
{
  CEngineStats stats;
  Ac3(stats);
  const std::list<CActiveAEStream*> none;
  stats.UpdateSinkDelay(Device(200), 0);
  stats.AddSamples(2, none); // two packets of the stream on their way to the sink
  EXPECT_NEAR(DelayMs(stats), 264, SLACK_MS);
  stats.SinkWrites(0.032); // the sink writes a frame of its silence before them
  EXPECT_NEAR(DelayMs(stats), 296, SLACK_MS);
  stats.UpdateSinkDelay(Device(200), 0); // the device holds it
  EXPECT_NEAR(DelayMs(stats), 264, SLACK_MS);
}

// A gap of several pieces counts what is left of it after each piece the device holds
TEST(TestActiveAEEngineStats, GapInPieces)
{
  CEngineStats stats;
  Ac3(stats);
  stats.UpdateSinkDelay(Device(50), 0, 0.080);
  EXPECT_NEAR(DelayMs(stats), 130, SLACK_MS);
  stats.UpdateSinkDelay(Device(82), 0, 0.048);
  EXPECT_NEAR(DelayMs(stats), 130, SLACK_MS);
  stats.UpdateSinkDelay(Device(130), 0, 0.0);
  EXPECT_NEAR(DelayMs(stats), 130, SLACK_MS);
}

// PCM: the same, in samples
TEST(TestActiveAEEngineStats, OwnSoundPcm)
{
  CEngineStats stats;
  stats.Reset(48000, true);
  const std::list<CActiveAEStream*> none;
  stats.UpdateSinkDelay(Device(100), 0);
  stats.AddSamples(480, none);
  stats.SinkWrites(0.050);
  EXPECT_NEAR(DelayMs(stats), 160, SLACK_MS);
  stats.Reset(48000, true); // a new output has nothing of the old one
  EXPECT_NEAR(DelayMs(stats), 0, SLACK_MS);
}
