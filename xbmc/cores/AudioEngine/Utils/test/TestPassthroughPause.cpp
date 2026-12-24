/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// PassthroughPause.h: the reckoning of a pause of passthrough that keeps its sound, and what goes
// out to the receiver around it, packed by the packer of the sink (CAEBitstreamPacker): IEC 61937
// bursts of the stream, pause bursts while paused and before the sound comes back, nothing else.

#include "cores/AudioEngine/Utils/AEBitstreamPacker.h"
#include "cores/AudioEngine/Utils/AEStreamInfo.h"
#include "cores/AudioEngine/Utils/PassthroughPause.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include <gtest/gtest.h>

using namespace AE::PTPAUSE;
using namespace std::chrono_literals;

namespace
{
Clock::time_point At(double ms)
{
  return Clock::time_point(std::chrono::microseconds(static_cast<long long>(ms * 1000)));
}

uint16_t Word(const uint8_t* b, size_t i)
{
  uint16_t w;
  memcpy(&w, b + i * 2, 2);
  return w;
}

// a burst of the stream: the preambles, its data type, and the length that the type has
void ExpectBurst(const uint8_t* b, unsigned int size, unsigned int expectedSize, uint16_t type)
{
  ASSERT_EQ(expectedSize, size);
  EXPECT_EQ(0xF872, Word(b, 0));
  EXPECT_EQ(0x4E1F, Word(b, 1));
  EXPECT_EQ(type, Word(b, 2) & 0x1F);
  EXPECT_NE(0, Word(b, 3));
}

// pause bursts (IEC 61937-1, data type 3, 32 bits of payload) repeated every period, the first one
// with the gap in samples of the stream, as long as the pause
void ExpectPause(const uint8_t* b,
                 unsigned int size,
                 unsigned int periodBytes,
                 unsigned int millis,
                 unsigned int rate,
                 unsigned int repetition,
                 unsigned int encodedRate)
{
  const double periodMs = static_cast<double>(repetition) / rate * 1000;
  const unsigned int periods = static_cast<unsigned int>(millis / periodMs);
  ASSERT_EQ(periods * periodBytes, size);
  for (unsigned int p = 0; p < periods; ++p)
  {
    const uint8_t* q = b + p * periodBytes;
    ASSERT_EQ(0xF872, Word(q, 0)) << "period " << p;
    ASSERT_EQ(0x4E1F, Word(q, 1)) << "period " << p;
    ASSERT_EQ(3, Word(q, 2)) << "period " << p;
    ASSERT_EQ(32, Word(q, 3)) << "period " << p;
  }
  EXPECT_EQ(static_cast<uint16_t>(encodedRate * millis / 1000), Word(b, 4));
}

struct Format
{
  CAEStreamInfo::DataType type;
  unsigned int frameBytes; // the packet of the stream given to the packer
  unsigned int burstBytes; // the burst it is packed in
  uint16_t dataType;
  unsigned int repetition; // of a pause burst, in frames
  int frameMs; // GetDuration(), whole
};

CAEStreamInfo Info(const Format& f)
{
  CAEStreamInfo info;
  info.m_type = f.type;
  info.m_sampleRate = 48000;
  info.m_channels = 2;
  info.m_repeat = 1;
  info.m_dtsPeriod = 2048;
  return info;
}

const Format FORMATS[] = {
    {CAEStreamInfo::STREAM_TYPE_AC3, 1792, 6144, 0x01, 3, 32},
    {CAEStreamInfo::STREAM_TYPE_EAC3, 2560, 24576, 0x15, 4, 32},
    {CAEStreamInfo::STREAM_TYPE_TRUEHD, 61440, 61440, 0x16, 4, 20},
    {CAEStreamInfo::STREAM_TYPE_DTSHD_MA, 3000, 8192, 0x11, 3, 10},
};
} // namespace

TEST(TestPassthroughPause, TheClockIsNotedOnlyWhileItRuns)
{
  std::optional<ClockRead> last;
  NoteClock(last, At(0), 1000.0);
  ASSERT_TRUE(last);
  NoteClock(last, At(20), 1020.0);
  EXPECT_EQ(At(20), last->at);
  // it stopped: the reading of before stays
  NoteClock(last, At(40), 1020.0);
  NoteClock(last, At(60), 1020.0);
  EXPECT_EQ(At(20), last->at);
  EXPECT_DOUBLE_EQ(1020.0, last->clockMs);
}

TEST(TestPassthroughPause, TheClockStoppedBetweenTwoReadings)
{
  // read at 20 ms; at 52 ms it has run 10 ms only: it reached that at 30 ms and stood since
  std::optional<ClockRead> last = ClockRead{At(20), 1020.0};
  NoteClock(last, At(52), 1030.0);
  EXPECT_EQ(At(30), last->at);
  EXPECT_NEAR(22.0, *FrozenFor(last, At(52), 1030.0), 1e-9);
  // and later readings of the clock standing still change nothing
  NoteClock(last, At(80), 1030.0);
  EXPECT_NEAR(50.0, *FrozenFor(last, At(80), 1030.0), 1e-9);
  // a clock that ran (1 % slower), jumped ahead, or went back is taken as it reads
  last = ClockRead{At(100), 2000.0};
  NoteClock(last, At(132), 2031.7);
  EXPECT_EQ(At(132), last->at);
  NoteClock(last, At(140), 2100.0);
  EXPECT_EQ(At(140), last->at);
  NoteClock(last, At(150), 1900.0);
  EXPECT_EQ(At(150), last->at);
  EXPECT_DOUBLE_EQ(1900.0, last->clockMs);
}

TEST(TestPassthroughPause, AClockMovedBackWhileItRanDoesNotStandStillAfter)
{
  // it runs, read every 20 ms; at 50 ms the player moves it back by 30 ms (it follows a start that
  // was off) and it runs on; it stops at 170 ms
  std::optional<ClockRead> last;
  NoteClock(last, At(0), 1000.0);
  NoteClock(last, At(40), 1040.0);
  NoteClock(last, At(60), 1030.0); // went back: taken as it reads
  EXPECT_EQ(At(60), last->at);
  NoteClock(last, At(80), 1050.0);
  NoteClock(last, At(100), 1070.0);
  NoteClock(last, At(160), 1130.0);
  EXPECT_EQ(At(160), last->at);
  NoteClock(last, At(180), 1140.0);
  NoteClock(last, At(200), 1140.0);
  ASSERT_TRUE(FrozenFor(last, At(200), 1140.0));
  EXPECT_NEAR(30.0, *FrozenFor(last, At(200), 1140.0), 1e-9);
  // moved back by less than it ran between two readings: one reading reads a stand, the next
  // one puts it right
  last.reset();
  NoteClock(last, At(0), 1000.0);
  NoteClock(last, At(20), 1020.0);
  NoteClock(last, At(70), 1040.0); // ran 50 ms, moved back by 30
  EXPECT_EQ(At(40), last->at);
  NoteClock(last, At(90), 1060.0);
  EXPECT_EQ(At(90), last->at);
  NoteClock(last, At(110), 1080.0);
  NoteClock(last, At(130), 1080.0); // it stopped at 110 ms
  EXPECT_NEAR(20.0, *FrozenFor(last, At(130), 1080.0), 1e-9);
}

TEST(TestPassthroughPause, HowLongTheClockStood)
{
  std::optional<ClockRead> last;
  EXPECT_FALSE(FrozenFor(last, At(100), 1000.0));
  last = ClockRead{At(100), 1000.0};
  // read at 100 ms, it ran 30 ms more and then stopped; at 150 ms it has stood 20 ms
  ASSERT_TRUE(FrozenFor(last, At(150), 1030.0));
  EXPECT_NEAR(20.0, *FrozenFor(last, At(150), 1030.0), 1e-9);
  // it never stopped
  EXPECT_NEAR(0.0, *FrozenFor(last, At(150), 1050.0), 1e-9);
  // too old a reading, a clock that went back, one that ran faster than time
  EXPECT_FALSE(FrozenFor(last, At(100 + CLOCK_READ_MAX_AGE_MS + 1), 1030.0));
  EXPECT_FALSE(FrozenFor(last, At(150), 990.0));
  EXPECT_FALSE(FrozenFor(last, At(150), 1100.0));
}

TEST(TestPassthroughPause, AClockAtAnotherSpeedRunsAtItsSpeed)
{
  // Read every 40 ms, a clock at 1.5 or 0.8 times real time is one that runs; it stops 10 ms after
  // the reading at 120 ms, and at 160 ms it has stood still for 30 ms. Taken for one at 1, the fast
  // one runs faster than time (nothing is known then, and a pause lets the sound go) and the slow
  // one stood still a fifth of the time.
  for (const double speed : {1.5, 0.8, 1.0427})
  {
    std::optional<ClockRead> last;
    for (int t = 0; t <= 120; t += 40)
    {
      NoteClock(last, At(t), 1000.0 + t * speed, speed);
      EXPECT_EQ(At(t), last->at) << "speed " << speed;
      ASSERT_TRUE(FrozenFor(last, At(t + 20), 1000.0 + (t + 20) * speed, speed));
      EXPECT_NEAR(0.0, *FrozenFor(last, At(t + 20), 1000.0 + (t + 20) * speed, speed), 1e-9);
    }
    const double stopped = 1000.0 + 130 * speed;
    ASSERT_TRUE(FrozenFor(last, At(160), stopped, speed));
    EXPECT_NEAR(30.0, *FrozenFor(last, At(160), stopped, speed), 1e-9) << "speed " << speed;
    NoteClock(last, At(160), stopped, speed);
    EXPECT_NEAR(30.0, *FrozenFor(last, At(160), stopped, speed), 1e-3) << "speed " << speed;
  }
}

TEST(TestPassthroughPause, WhatAPacketGivenBackIsKeptAs)
{
  EXPECT_EQ(Kept::SOUND, Classify(true, false, 61440, 0));
  EXPECT_EQ(Kept::PAUSE, Classify(true, false, 0, 20)); // muted while the sync was measured
  EXPECT_EQ(Kept::NOTHING, Classify(true, false, 0, 0)); // left out for the sync
  EXPECT_EQ(Kept::PAUSE, Classify(false, true, 0, 13));
  EXPECT_EQ(Kept::PAUSE, Classify(true, false, 0, 0.667)); // less than a millisecond
  EXPECT_EQ(Kept::NOTHING, Classify(false, true, 0, 0));
  EXPECT_EQ(Kept::UNKNOWN, Classify(false, false, 61440, 0));
}

TEST(TestPassthroughPause, TheGapBeforeTheSoundComesBack)
{
  // 215 ms played with the picture stopped, which moved 3 ms before the engine heard of the resume
  // and 2 ms more since; the device holds 195 ms of silence: 15 ms more
  EXPECT_NEAR(15.0, GapMs(212.0, 2.0, 195.0), 1e-9);
  // the device holds more than that already: none (the sound is late by the rest)
  EXPECT_DOUBLE_EQ(0.0, GapMs(212.0, 2.0, 230.0));
  EXPECT_DOUBLE_EQ(0.0, GapMs(-40.0, 0.0, 0.0));
}

TEST(TestPassthroughPause, TheGapGoesInPiecesOfAFrame)
{
  const double frame = 1000.0 / 48000; // a frame of the output
  for (const double total : {0.0, 0.01, 0.4, 0.6, 1.0, 7.3, 10.6667, 19.5, 20.0, 47.0, 212.49})
  {
    double left = total;
    double sum = 0;
    int pieces = 0;
    for (double piece = GapPiece(left, 20.0, frame); piece > 0; piece = GapPiece(left, 20.0, frame))
    {
      EXPECT_LE(piece, 20.0);
      sum += piece;
      left -= piece;
      ASSERT_LT(++pieces, 100);
    }
    // all of it, to half a frame of the output
    EXPECT_NEAR(total, sum, frame / 2) << total;
  }
  EXPECT_EQ(0.0, GapPiece(50.0, 0.0, frame));
}

TEST(TestPassthroughPause, TheSilenceOfAPauseStaysUnderTheSoundThatWasThere)
{
  // a device of 200 ms, frames of 20: the silence is written up to 140 ms, never past 160
  EXPECT_FALSE(HeldSilenceWaitMs(100.0, 200.0, 20.0));
  EXPECT_FALSE(HeldSilenceWaitMs(120.0, 200.0, 20.0));
  ASSERT_TRUE(HeldSilenceWaitMs(130.0, 200.0, 20.0));
  EXPECT_NEAR(10.0, *HeldSilenceWaitMs(130.0, 200.0, 20.0), 1e-9);
  EXPECT_NEAR(40.0, *HeldSilenceWaitMs(160.0, 200.0, 20.0), 1e-9);
  // the sound held when the pause came (the sink writes it as the device has room for a frame) is
  // at least 180 ms: more than the silence ever is
  for (double device = 0; device <= 200.0; device += 0.5)
  {
    if (!HeldSilenceWaitMs(device, 200.0, 20.0))
    {
      EXPECT_LE(device + 20.0, 200.0 - 20.0 - 20.0);
    }
  }
  // a device too small for that still gets a frame
  EXPECT_FALSE(HeldSilenceWaitMs(0.0, 40.0, 20.0));
  EXPECT_TRUE(HeldSilenceWaitMs(10.0, 40.0, 20.0));
}

TEST(TestPassthroughPause, SilenceKeptLow)
{
  // written once the device is down to 100 ms, whatever it can hold
  EXPECT_FALSE(LowSilenceWaitMs(0.0, 200.0));
  EXPECT_FALSE(LowSilenceWaitMs(100.0, 500.0));
  ASSERT_TRUE(LowSilenceWaitMs(120.0, 200.0));
  EXPECT_NEAR(20.0, *LowSilenceWaitMs(120.0, 200.0), 1e-9);
  // one that holds less than twice that: half of it
  EXPECT_FALSE(LowSilenceWaitMs(30.0, 60.0));
  ASSERT_TRUE(LowSilenceWaitMs(40.0, 60.0));
  EXPECT_NEAR(10.0, *LowSilenceWaitMs(40.0, 60.0), 1e-9);
  // the next sound has its place: the piece ends before it
  EXPECT_FALSE(LowSilenceWaitMs(60.0, 200.0, 80.0, 20.0));
  ASSERT_TRUE(LowSilenceWaitMs(90.0, 200.0, 80.0, 20.0));
  EXPECT_NEAR(30.0, *LowSilenceWaitMs(90.0, 200.0, 80.0, 20.0), 1e-9);
  // far enough, it changes nothing; too near, the device keeps 50 ms, or half of what it can hold
  EXPECT_FALSE(LowSilenceWaitMs(100.0, 200.0, 180.0, 20.0));
  EXPECT_FALSE(LowSilenceWaitMs(50.0, 200.0, 10.0, 20.0));
  ASSERT_TRUE(LowSilenceWaitMs(60.0, 200.0, 10.0, 20.0));
  EXPECT_NEAR(10.0, *LowSilenceWaitMs(60.0, 200.0, 10.0, 20.0), 1e-9);
  EXPECT_FALSE(LowSilenceWaitMs(30.0, 60.0, 0.0, 20.0));
}

TEST(TestPassthroughPause, PauseBurstsWhileTheSoundIsKept)
{
  for (const bool streaming : {false, true})
    for (const bool packed : {false, true})
    {
      // not held: as Kodi has it (bool burst = m_extStreaming && (m_packer->GetBuffer()[0] != 0)),
      // with whether a frame was packed kept apart from what the packer made last
      EXPECT_EQ(streaming && packed, AsBursts(streaming, false, packed));
      // held: pause bursts once the stream was packed
      EXPECT_EQ(packed, AsBursts(streaming, true, packed));
      // the receiver woken at the start: pause bursts also before the first frame, while a
      // stream streams or is held; the silence of an output that nothing streams to stays zeros
      EXPECT_EQ(streaming, AsBursts(streaming, false, packed, true));
      EXPECT_TRUE(AsBursts(streaming, true, packed, true));
    }
}

// What the sink sends to the receiver around a pause that keeps the sound, for every format: a
// burst of the stream; while paused, the silence that keeps the device alive, one frame of pause
// at a time (the packer packs it once and sends the same again); at the resume the gap, in pieces,
// and then the stream again. Every buffer is a valid IEC 61937 burst, or valid pause bursts.
TEST(TestPassthroughPause, WhatGoesOutAroundAPauseIsIEC61937)
{
  for (const Format& f : FORMATS)
  {
    SCOPED_TRACE(f.dataType);
    CAEStreamInfo info = Info(f);
    const unsigned int rate = CAEBitstreamPacker::GetOutputRate(info);
    const unsigned int frameSize = CAEBitstreamPacker::GetOutputChannelMap(info).Count() * 2;
    const unsigned int periodBytes = f.repetition * frameSize;
    std::vector<uint8_t> frame(f.frameBytes, 0x5A);
    frame[5] = 0; // (an AC-3 bitstream mode of 0)

    CAEBitstreamPacker packer;
    packer.Reset();
    packer.Pack(info, frame.data(), static_cast<int>(frame.size()));
    ExpectBurst(packer.GetBuffer(), packer.GetSize(), f.burstBytes, f.dataType);

    // paused, the sound kept: not streaming, held
    for (int i = 0; i < 3; ++i)
    {
      const bool burst = AsBursts(false, true, packer.HasPackedAudio());
      EXPECT_TRUE(burst);
      EXPECT_EQ(i == 0, packer.PackPause(info, f.frameMs, burst)); // then the same one again
      ExpectPause(packer.GetBuffer(), packer.GetSize(), periodBytes, f.frameMs, rate, f.repetition,
                  info.m_sampleRate);
    }

    // resumed: streaming; a gap of 7 ms and of a frame, then the stream
    for (const int piece : {7, f.frameMs})
    {
      const bool burst = AsBursts(true, false, packer.HasPackedAudio());
      EXPECT_TRUE(burst);
      packer.PackPause(info, piece, burst);
      ExpectPause(packer.GetBuffer(), packer.GetSize(), periodBytes, piece, rate, f.repetition,
                  info.m_sampleRate);
    }
    packer.Reset();
    packer.Pack(info, frame.data(), static_cast<int>(frame.size()));
    ExpectBurst(packer.GetBuffer(), packer.GetSize(), f.burstBytes, f.dataType);
  }
}

// As Kodi has it, the silence of a pause is zeros: no burst, which the receiver takes for the end
// of the stream (and locks onto it again at the resume).
TEST(TestPassthroughPause, APauseThatDoesNotKeepTheSoundSendsZerosAsBefore)
{
  for (const Format& f : FORMATS)
  {
    SCOPED_TRACE(f.dataType);
    CAEStreamInfo info = Info(f);
    std::vector<uint8_t> frame(f.frameBytes, 0x5A);
    frame[5] = 0;
    CAEBitstreamPacker packer;
    packer.Pack(info, frame.data(), static_cast<int>(frame.size()));
    const bool burst = AsBursts(false, false, packer.HasPackedAudio());
    EXPECT_FALSE(burst);
    packer.PackPause(info, f.frameMs, burst);
    ASSERT_GT(packer.GetSize(), 0u);
    const uint8_t* b = packer.GetBuffer();
    EXPECT_TRUE(std::all_of(b, b + packer.GetSize(), [](uint8_t v) { return v == 0; }));
  }
}

// A pause that kept the sound and is let go (a seek, a stop): the silence that follows is zeros, as
// after a pause that keeps nothing (the packer packs it again: it was pause bursts of the same length)
TEST(TestPassthroughPause, ThePauseBurstsOfAPauseLetGoAreNotSentOn)
{
  for (const Format& f : FORMATS)
  {
    SCOPED_TRACE(f.dataType);
    CAEStreamInfo info = Info(f);
    std::vector<uint8_t> frame(f.frameBytes, 0x5A);
    frame[5] = 0;
    CAEBitstreamPacker packer;
    packer.Pack(info, frame.data(), static_cast<int>(frame.size()));
    ASSERT_TRUE(packer.PackPause(info, f.frameMs, AsBursts(false, true, packer.HasPackedAudio())));
    ASSERT_EQ(0xF872, Word(packer.GetBuffer(), 0));
    // let go: zeros, packed again although the pause is as long
    EXPECT_TRUE(packer.PackPause(info, f.frameMs, AsBursts(false, false, packer.HasPackedAudio())));
    ASSERT_GT(packer.GetSize(), 0u);
    const uint8_t* b = packer.GetBuffer();
    EXPECT_TRUE(std::all_of(b, b + packer.GetSize(), [](uint8_t v) { return v == 0; }));
  }
}

// A seek, or a pause that kept nothing, with the device kept alive: the sink sends its silence as
// zeros while nothing streams, and then, the stream streaming again, the packets that the sync
// turns into pauses while it measures, as long as a frame (as its silence is). Those go out as
// pause bursts, as before the seek: Kodi sent them as zeros until the first frame, the zeros of
// the silence kept as the last thing packed (its first byte, 0, read as "nothing packed yet") and
// sent on as the pause asked for (the same length).
TEST(TestPassthroughPause, PausesAfterTheSilenceOfASeekArePauseBursts)
{
  for (const Format& f : FORMATS)
  {
    SCOPED_TRACE(f.dataType);
    CAEStreamInfo info = Info(f);
    const unsigned int rate = CAEBitstreamPacker::GetOutputRate(info);
    const unsigned int frameSize = CAEBitstreamPacker::GetOutputChannelMap(info).Count() * 2;
    const unsigned int periodBytes = f.repetition * frameSize;
    std::vector<uint8_t> frame(f.frameBytes, 0x5A);
    frame[5] = 0;
    CAEBitstreamPacker packer;
    packer.Reset();
    packer.Pack(info, frame.data(), static_cast<int>(frame.size()));
    // the seek: nothing streams, the silence of the sink (a frame long) is zeros
    const bool silence = AsBursts(false, false, packer.HasPackedAudio());
    EXPECT_FALSE(silence);
    ASSERT_TRUE(packer.PackPause(info, f.frameMs, silence));
    const uint8_t* b = packer.GetBuffer();
    EXPECT_TRUE(std::all_of(b, b + packer.GetSize(), [](uint8_t v) { return v == 0; }));
    // streaming again: the pauses of the sync, a frame long, are pause bursts
    for (int i = 0; i < 2; ++i)
    {
      const bool burst = AsBursts(true, false, packer.HasPackedAudio());
      EXPECT_TRUE(burst);
      EXPECT_EQ(i == 0, packer.PackPause(info, f.frameMs, burst)); // then the same one again
      ExpectPause(packer.GetBuffer(), packer.GetSize(), periodBytes, f.frameMs, rate, f.repetition,
                  info.m_sampleRate);
    }
  }
}
