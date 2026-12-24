/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

// Hades: the timing of a subtitle file matched to the speech of the video's sound. Pure code, without
// Kodi: the speech heard is one value a 10 ms frame of the video's time, the cues are the times of the
// lines of the file, and the result says where each line goes. Tested on the build host.

#include <cstdint>
#include <string>
#include <vector>

namespace KODI::SUBTITLES::SPEECH
{

//! one frame of the speech timeline is 10 ms of the video's time
constexpr int FRAME_MS = 10;

//! a frame of the timeline: speech heard, no speech heard, or not heard (not played yet, or skipped)
constexpr int8_t SPEECH = 1;
constexpr int8_t NO_SPEECH = -1;
constexpr int8_t NOT_HEARD = 0;

//! a line of the subtitle file: its times in the file, in milliseconds
struct Cue
{
  double startMs{0.0};
  double endMs{0.0};
};

struct AlignOptions
{
  //! the largest shift searched, either way
  double maxOffsetMs{300000.0};
  //! the ratios of frame rates searched (the subtitles timed for another rate of the same film)
  std::vector<double> scales{1.0,
                             25.0 / (24000.0 / 1001.0),
                             (24000.0 / 1001.0) / 25.0,
                             25.0 / 24.0,
                             24.0 / 25.0,
                             24.0 / (24000.0 / 1001.0),
                             (24000.0 / 1001.0) / 24.0,
                             (30000.0 / 1001.0) / 25.0,
                             25.0 / (30000.0 / 1001.0)};
  //! what has to be heard before any answer: frames heard, frames of speech, lines under them
  int minHeardFrames{9000};
  int minSpeechFrames{2000};
  int minCuesHeard{15};
  //! how far the best shift of a part stands out of all shifts searched (robust z)
  double minConfidence{7.0};
  //! and over the best shift outside its own peak (robust z), so that it is not one of two
  double minMargin{4.0};
  //! a frame rate other than the film's only when it scores this much more (in robust z) than 1:1
  double minScaleGain{3.0};
  //! the cost of one more cut (a part of the film shifted apart), in frames of agreement (10 ms each)
  double cutPenalty{1500.0};
  //! each part between cuts: lines heard it needs of its own, and how far its best shift has to stand
  //! out when there are several parts (robust z; the margin is the same as for one part)
  int minCuesPerPart{10};
  double minPartConfidence{5.0};
  //! the start of a line is placed on the start of its speech: the lines after this much silence
  //! (frames) are the ones used, searched this far either way of the first match (frames)
  int onsetGapFrames{50};
  int onsetSearchFrames{150};
  int minOnsets{6};
  //! one shift smaller than this (ms), at the film's frame rate, leaves the file as it is: subtitles
  //! start up to a few tenths before or after the speech by how they are timed
  double inStepMs{120.0};
};

//! a part of the film with one shift: from the line that starts at fileStartMs in the file
struct Part
{
  double fileStartMs{0.0};
  int cues{0}; //!< lines in it
  int cuesHeard{0}; //!< of them, lines that fall where the sound was heard
  double offsetMs{0.0};
  double confidence{0.0};
};

struct Alignment
{
  //! enough was heard and the best match stands out: the result can be used
  bool sure{false};
  //! why not, or what was found, in plain words for kodi.log
  std::string reason;
  //! the video's time of a line = scale * its time in the file + the offset of its part
  double scale{1.0};
  std::vector<Part> parts;
  //! for each cue given (same order): its new start and end, in the video's time (ms)
  std::vector<double> startMs;
  std::vector<double> endMs;
  //! the lowest confidence and margin of the parts, and what was heard
  double confidence{0.0};
  double margin{0.0};
  int64_t heardFrames{0};
  int64_t speechFrames{0};
  int cuesHeard{0};

  //! the shift of the line at a time of the file (ms), for messages
  double OffsetAt(double fileMs) const;
};

/*!
 * \brief Match the lines of a subtitle file to the speech heard.
 * \param speech one value a frame (SPEECH, NO_SPEECH, NOT_HEARD); frame k is the video's time
 *        k * FRAME_MS
 * \param cues the lines of the file, in any order
 */
Alignment Align(const std::vector<int8_t>& speech,
                const std::vector<Cue>& cues,
                const AlignOptions& options = AlignOptions());

/*!
 * \brief When a match is used: the first one only once the next one agrees with it, and a change of
 * a match in use only once two in a row agree on it. A match that is not sure changes nothing.
 */
class CSyncPolicy
{
public:
  //! a new match; true when it is to be used from now on (then Applied() is it)
  bool Offer(const Alignment& alignment);
  bool HasApplied() const { return m_haveApplied; }
  const Alignment& Applied() const { return m_applied; }
  void Reset();

  //! two matches place every line within this of each other (ms)
  static constexpr double AGREE_MS = 100.0;
  //! a match in use is replaced only when a line moves by more than this (ms)
  static constexpr double CHANGE_MS = 30.0;

private:
  static double LargestMove(const Alignment& a, const Alignment& b);

  Alignment m_candidate;
  bool m_haveCandidate{false};
  Alignment m_applied;
  bool m_haveApplied{false};
};

//! a ratio of frame rates in words ("25 fps to 23.976 fps"), or empty for 1:1
std::string DescribeScale(double scale);

} // namespace KODI::SUBTITLES::SPEECH
