/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "SpeechAlign.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numeric>

namespace KODI::SUBTITLES::SPEECH
{
namespace
{
// the coarse search moves 4 frames (40 ms) a step; the fine one 1 frame around the best
constexpr int64_t COARSE = 4;
// the start of a line against the start of its speech: speech wanted in the 400 ms after it, and
// none in the 300 ms before it
constexpr int64_t ONSET_AFTER = 40;
constexpr int64_t ONSET_BEFORE = 30;

// the sums of the timeline: speech +1, no speech -1, not heard 0; and the frames heard
class CSums
{
public:
  explicit CSums(const std::vector<int8_t>& speech)
  {
    const size_t n = speech.size();
    m_agree.assign(n + 1, 0);
    m_heard.assign(n + 1, 0);
    for (size_t k = 0; k < n; ++k)
    {
      m_agree[k + 1] = m_agree[k] + speech[k];
      m_heard[k + 1] = m_heard[k] + (speech[k] != NOT_HEARD ? 1 : 0);
      if (speech[k] == SPEECH)
        ++m_speech;
      if (speech[k] != NOT_HEARD)
      {
        if (m_first < 0)
          m_first = static_cast<int64_t>(k);
        m_last = static_cast<int64_t>(k);
      }
    }
  }

  //! speech minus no speech over the frames [a, b)
  int64_t Agree(int64_t a, int64_t b) const { return Range(m_agree, a, b); }
  //! frames heard over [a, b)
  int64_t Heard(int64_t a, int64_t b) const { return Range(m_heard, a, b); }
  int64_t HeardTotal() const { return m_heard.back(); }
  int64_t Speech() const { return m_speech; }
  int64_t First() const { return m_first; }
  int64_t Last() const { return m_last; }

private:
  static int64_t Range(const std::vector<int64_t>& p, int64_t a, int64_t b)
  {
    const int64_t n = static_cast<int64_t>(p.size()) - 1;
    a = std::clamp<int64_t>(a, 0, n);
    b = std::clamp<int64_t>(b, 0, n);
    return b > a ? p[b] - p[a] : 0;
  }

  std::vector<int64_t> m_agree;
  std::vector<int64_t> m_heard;
  int64_t m_speech{0};
  int64_t m_first{-1};
  int64_t m_last{-1};
};

// the lines in frames, at one scale, in the order of their start
struct CueFrames
{
  std::vector<int64_t> start;
  std::vector<int64_t> end;
  std::vector<size_t> index; // into the cues given
  std::vector<bool> onset; // the line starts after silence: its start is the start of speech
  int64_t longest{0};
};

CueFrames ToFrames(const std::vector<Cue>& cues, double scale, int64_t onsetGap)
{
  std::vector<size_t> order(cues.size());
  std::iota(order.begin(), order.end(), 0);
  std::stable_sort(order.begin(), order.end(),
                   [&cues](size_t a, size_t b) { return cues[a].startMs < cues[b].startMs; });
  CueFrames f;
  int64_t lastEnd = std::numeric_limits<int64_t>::min() / 2;
  for (size_t i : order)
  {
    const int64_t s = std::llround(scale * cues[i].startMs / FRAME_MS);
    const int64_t e = std::llround(scale * cues[i].endMs / FRAME_MS);
    if (e <= s)
      continue; // a line without a duration says nothing about where speech is
    f.start.push_back(s);
    f.end.push_back(e);
    f.index.push_back(i);
    f.onset.push_back(s - lastEnd >= onsetGap);
    lastEnd = std::max(lastEnd, e);
    f.longest = std::max(f.longest, e - s);
  }
  return f;
}

// the agreement of the lines [from, to) of f shifted by `offset` frames
int64_t Score(const CSums& sums, const CueFrames& f, size_t from, size_t to, int64_t offset)
{
  int64_t score = 0;
  for (size_t i = from; i < to; ++i)
    score += sums.Agree(f.start[i] + offset, f.end[i] + offset);
  return score;
}

// the lines of f that can reach the frames heard when shifted by `offset`
std::pair<size_t, size_t> Reach(const CSums& sums, const CueFrames& f, int64_t offset)
{
  const int64_t lo = sums.First() - offset - f.longest;
  const int64_t hi = sums.Last() + 1 - offset;
  const size_t from =
      static_cast<size_t>(std::lower_bound(f.start.begin(), f.start.end(), lo) - f.start.begin());
  const size_t to =
      static_cast<size_t>(std::lower_bound(f.start.begin(), f.start.end(), hi) - f.start.begin());
  return {from, std::max(from, to)};
}

struct Peak
{
  int64_t offset{0}; // frames
  double confidence{0.0}; // robust z of the best against all shifts searched
  double margin{0.0}; // robust z of the best over the best outside its own peak
};

// the coarse scores of a set of lines: the agreement at each shift, and the frames of the lines heard
struct Scores
{
  std::vector<double> agree;
  std::vector<double> heard;
};

// the best shift of `scores` (one a coarse step from firstOffset): the one whose agreement exceeds
// most what lines laid at random would get, given the share of speech in what was heard (`speechShare`),
// in standard units of the frames of the lines heard; how far it stands out of all shifts (robust z:
// (best - median) / (1.4826 * median absolute deviation)), and how far above the best shift outside its
// own peak (where the values fall below half way to the median, and one second more)
Peak PeakOf(const Scores& scores, int64_t firstOffset, double speechShare)
{
  Peak p;
  const size_t n = scores.agree.size();
  if (n < 3)
    return p;
  const double expected = 2.0 * speechShare - 1.0; // the agreement of a frame laid at random
  std::vector<double> mean(n, 0.0);
  size_t bi = 0;
  for (size_t i = 0; i < n; ++i)
  {
    if (scores.heard[i] > 0.0)
      mean[i] = (scores.agree[i] - expected * scores.heard[i]) / std::sqrt(scores.heard[i]);
    if (mean[i] > mean[bi])
      bi = i;
  }
  std::vector<double> v(mean);
  p.offset = firstOffset + static_cast<int64_t>(bi) * COARSE;
  const double best = mean[bi];

  std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
  const double median = v[v.size() / 2];
  for (double& x : v)
    x = std::fabs(x - median);
  std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
  const double spread = 1.4826 * v[v.size() / 2];
  if (spread <= 0.0)
    return p;
  p.confidence = (best - median) / spread;

  const double half = median + 0.5 * (best - median);
  const size_t guard = static_cast<size_t>(1000 / FRAME_MS / COARSE);
  size_t lo = bi;
  while (lo > 0 && mean[lo - 1] >= half)
    --lo;
  size_t hi = bi;
  while (hi + 1 < n && mean[hi + 1] >= half)
    ++hi;
  lo = lo > guard ? lo - guard : 0;
  hi = std::min(n - 1, hi + guard);
  double second = -std::numeric_limits<double>::infinity();
  for (size_t i = 0; i < n; ++i)
  {
    if (i < lo || i > hi)
      second = std::max(second, mean[i]);
  }
  p.margin = std::isfinite(second) ? (best - second) / spread : p.confidence;
  return p;
}

// the coarse shifts of the lines [from, to), all of them reaching what was heard if `reach`
Scores CoarseScores(
    const CSums& sums, const CueFrames& f, size_t from, size_t to, int64_t range, bool reach)
{
  Scores scores;
  const size_t m = static_cast<size_t>(2 * range / COARSE + 1);
  scores.agree.reserve(m);
  scores.heard.reserve(m);
  for (int64_t off = -range; off <= range; off += COARSE)
  {
    size_t a = from;
    size_t b = to;
    if (reach)
    {
      const auto r = Reach(sums, f, off);
      a = std::max(a, r.first);
      b = std::min(b, r.second);
    }
    int64_t agree = 0;
    int64_t heard = 0;
    for (size_t i = a; i < b; ++i)
    {
      agree += sums.Agree(f.start[i] + off, f.end[i] + off);
      heard += sums.Heard(f.start[i] + off, f.end[i] + off);
    }
    scores.agree.push_back(static_cast<double>(agree));
    scores.heard.push_back(static_cast<double>(heard));
  }
  return scores;
}

// how well the starts of the lines [from, to) after silence fall on starts of speech at `offset`
int64_t OnsetScore(const CSums& sums, const CueFrames& f, size_t from, size_t to, int64_t offset)
{
  int64_t s = 0;
  for (size_t i = from; i < to; ++i)
  {
    if (!f.onset[i])
      continue;
    const int64_t t = f.start[i] + offset;
    s += sums.Agree(t, t + ONSET_AFTER) - sums.Agree(t - ONSET_BEFORE, t);
  }
  return s;
}

// the shift that puts the starts of the lines [from, to) after silence on the start of speech, within
// `search` frames of `around`; the whole lines frame by frame if too few such starts were heard
int64_t Refine(const CSums& sums,
               const CueFrames& f,
               size_t from,
               size_t to,
               int64_t around,
               const AlignOptions& options)
{
  const int64_t search = options.onsetSearchFrames;
  int onsets = 0;
  for (size_t i = from; i < to; ++i)
  {
    if (f.onset[i] && sums.Heard(f.start[i] + around - search - ONSET_BEFORE,
                                 f.start[i] + around + search + ONSET_AFTER) > 0)
      ++onsets;
  }
  int64_t best = around;
  if (onsets >= options.minOnsets)
  {
    int64_t bestScore = std::numeric_limits<int64_t>::min();
    for (int64_t d = 0; d <= search; ++d)
    {
      for (int64_t off : {around - d, around + d})
      {
        const int64_t s = OnsetScore(sums, f, from, to, off);
        if (s > bestScore)
        {
          bestScore = s;
          best = off;
        }
        if (d == 0)
          break;
      }
    }
    return best;
  }
  int64_t bestScore = Score(sums, f, from, to, around);
  for (int64_t d = 1; d <= 2 * COARSE; ++d)
  {
    for (int64_t off : {around - d, around + d})
    {
      const int64_t s = Score(sums, f, from, to, off);
      if (s > bestScore)
      {
        bestScore = s;
        best = off;
      }
    }
  }
  return best;
}

int CuesHeard(const CSums& sums, const CueFrames& f, size_t from, size_t to, int64_t offset)
{
  int n = 0;
  for (size_t i = from; i < to; ++i)
  {
    // at least half of the line heard
    const int64_t len = f.end[i] - f.start[i];
    if (2 * sums.Heard(f.start[i] + offset, f.end[i] + offset) >= len)
      ++n;
  }
  return n;
}

struct Run
{
  size_t from{0};
  size_t to{0};
  int64_t offset{0};
  double confidence{0.0};
  double margin{0.0};
};

// the lines cut in runs of one shift each, by dynamic programming over the lines: the shift of a line
// is the one of the line before, or another one at the cost of `penalty` frames of agreement
std::vector<Run> Runs(const CSums& sums, const CueFrames& f, int64_t range, double penalty)
{
  const size_t n = f.start.size();
  const size_t m = static_cast<size_t>(2 * range / COARSE + 1);
  std::vector<double> cost(m, 0.0);
  std::vector<double> next(m, 0.0);
  std::vector<bool> switched(n * m, false);
  std::vector<size_t> argminBefore(n, 0);
  for (size_t i = 0; i < n; ++i)
  {
    double minBefore = 0.0;
    if (i > 0)
    {
      const auto it = std::min_element(cost.begin(), cost.end());
      minBefore = *it;
      argminBefore[i] = static_cast<size_t>(it - cost.begin());
    }
    for (size_t j = 0; j < m; ++j)
    {
      const int64_t off = -range + static_cast<int64_t>(j) * COARSE;
      const double own = -static_cast<double>(sums.Agree(f.start[i] + off, f.end[i] + off));
      double before = 0.0;
      if (i > 0)
      {
        if (cost[j] <= minBefore + penalty)
          before = cost[j];
        else
        {
          before = minBefore + penalty;
          switched[i * m + j] = true;
        }
      }
      next[j] = own + before;
    }
    cost.swap(next);
  }
  std::vector<size_t> path(n, 0);
  path[n - 1] = static_cast<size_t>(std::min_element(cost.begin(), cost.end()) - cost.begin());
  for (size_t i = n - 1; i > 0; --i)
    path[i - 1] = switched[i * m + path[i]] ? argminBefore[i] : path[i];

  std::vector<Run> runs;
  for (size_t i = 0; i < n; ++i)
  {
    const int64_t off = -range + static_cast<int64_t>(path[i]) * COARSE;
    if (runs.empty() || runs.back().offset != off)
      runs.push_back({i, i + 1, off, 0.0, 0.0});
    else
      runs.back().to = i + 1;
  }
  return runs;
}

std::string Format(const char* fmt, double a, double b = 0.0, double c = 0.0)
{
  char buf[256];
  std::snprintf(buf, sizeof(buf), fmt, a, b, c);
  return buf;
}
} // namespace

double Alignment::OffsetAt(double fileMs) const
{
  double offset = parts.empty() ? 0.0 : parts.front().offsetMs;
  for (const Part& p : parts)
  {
    if (p.fileStartMs <= fileMs)
      offset = p.offsetMs;
  }
  return offset;
}

std::string DescribeScale(double scale)
{
  struct Rate
  {
    double from;
    double to;
    const char* text;
  };
  static const Rate rates[] = {
      {25.0, 24000.0 / 1001.0, "25 fps to 23.976 fps"},
      {24000.0 / 1001.0, 25.0, "23.976 fps to 25 fps"},
      {25.0, 24.0, "25 fps to 24 fps"},
      {24.0, 25.0, "24 fps to 25 fps"},
      {24.0, 24000.0 / 1001.0, "24 fps to 23.976 fps"},
      {24000.0 / 1001.0, 24.0, "23.976 fps to 24 fps"},
      {30000.0 / 1001.0, 25.0, "29.97 fps to 25 fps"},
      {25.0, 30000.0 / 1001.0, "25 fps to 29.97 fps"},
  };
  for (const Rate& r : rates)
  {
    if (std::fabs(scale - r.from / r.to) < 1e-6)
      return r.text;
  }
  if (std::fabs(scale - 1.0) < 1e-9)
    return "";
  return Format("x%.6f", scale);
}

Alignment Align(const std::vector<int8_t>& speech,
                const std::vector<Cue>& cues,
                const AlignOptions& options)
{
  Alignment result;
  const CSums sums(speech);
  result.heardFrames = sums.HeardTotal();
  result.speechFrames = sums.Speech();

  // until something is sure, every line keeps its time
  result.startMs.resize(cues.size());
  result.endMs.resize(cues.size());
  for (size_t i = 0; i < cues.size(); ++i)
  {
    result.startMs[i] = cues[i].startMs;
    result.endMs[i] = cues[i].endMs;
  }

  if (result.heardFrames < options.minHeardFrames || result.speechFrames < options.minSpeechFrames)
  {
    result.reason = Format("%.0f s heard, %.0f s of it speech: not enough yet",
                           static_cast<double>(result.heardFrames) * FRAME_MS / 1000.0,
                           static_cast<double>(result.speechFrames) * FRAME_MS / 1000.0);
    return result;
  }

  const int64_t range =
      static_cast<int64_t>(options.maxOffsetMs / FRAME_MS) / COARSE * COARSE; // frames
  const int64_t onsetGap = options.onsetGapFrames;
  const double share =
      static_cast<double>(result.speechFrames) / static_cast<double>(result.heardFrames);
  // how much of the film lies between the first and the last frame heard (ms)
  const double span = static_cast<double>(sums.Last() - sums.First()) * FRAME_MS;

  // 1. the ratio of frame rates: the one whose best single shift stands out most, 1:1 unless another
  //    is clearly better
  struct Candidate
  {
    double scale{1.0};
    CueFrames frames;
    Peak peak;
  };
  std::vector<Candidate> candidates;
  for (double scale : options.scales)
  {
    Candidate c;
    c.scale = scale;
    c.frames = ToFrames(cues, scale, onsetGap);
    if (c.frames.start.empty())
      continue;
    c.peak =
        PeakOf(CoarseScores(sums, c.frames, 0, c.frames.start.size(), range, true), -range, share);
    candidates.push_back(std::move(c));
  }
  if (candidates.empty())
  {
    result.reason = "no line has a duration";
    return result;
  }
  size_t chosen = 0;
  for (size_t i = 0; i < candidates.size(); ++i)
  {
    if (std::fabs(candidates[i].scale - 1.0) < 1e-9)
    {
      chosen = i;
      break;
    }
  }
  const size_t one = chosen;
  for (size_t i = 0; i < candidates.size(); ++i)
  {
    // another rate only when its drift over what was heard is more than a second, and it is better
    if (i != one && std::fabs(candidates[i].scale - 1.0) * span >= 1000.0 &&
        candidates[i].peak.confidence - candidates[one].peak.confidence >= options.minScaleGain &&
        (chosen == one || candidates[i].peak.confidence > candidates[chosen].peak.confidence))
      chosen = i;
  }
  // ratios a fraction of a percent apart (25 to 24 fps and 25 to 23.976 fps) drift apart by little
  // over a few minutes: of those that score about as well, the one whose lines start on the starts of
  // speech, to the frame
  if (std::fabs(candidates[chosen].scale - 1.0) > 1e-9)
  {
    size_t finest = chosen;
    int64_t finestScore = std::numeric_limits<int64_t>::min();
    for (size_t i = 0; i < candidates.size(); ++i)
    {
      const Candidate& c = candidates[i];
      if (std::fabs(c.scale / candidates[chosen].scale - 1.0) > 0.003 ||
          c.peak.confidence < candidates[chosen].peak.confidence - options.minScaleGain)
        continue;
      const size_t all = c.frames.start.size();
      const int64_t off = Refine(sums, c.frames, 0, all, c.peak.offset, options);
      const int64_t score = OnsetScore(sums, c.frames, 0, all, off);
      if (score > finestScore)
      {
        finestScore = score;
        finest = i;
      }
    }
    chosen = finest;
  }
  const Candidate& best = candidates[chosen];
  const CueFrames& f = best.frames;
  const size_t n = f.start.size();

  // 2. the parts: runs of lines with a shift each, found by dynamic programming (one run when the
  //    file has no cut). A run with too few lines heard of its own joins the one before it (the first,
  //    the one after it). Every run left has to stand out on its own, or nothing is sure.
  std::vector<Run> found;
  if (n >= 2)
    found = Runs(sums, f, range, options.cutPenalty);
  else
    found.push_back({0, n, best.peak.offset, 0.0, 0.0});
  std::vector<Run> runs;
  for (const Run& r : found)
  {
    if (!runs.empty() && CuesHeard(sums, f, r.from, r.to, r.offset) < options.minCuesPerPart)
      runs.back().to = r.to;
    else if (!runs.empty() && CuesHeard(sums, f, runs.back().from, runs.back().to,
                                        runs.back().offset) < options.minCuesPerPart)
    {
      runs.back().to = r.to;
      runs.back().offset = r.offset;
    }
    else
      runs.push_back(r);
  }
  for (Run& r : runs)
  {
    const int heard = CuesHeard(sums, f, r.from, r.to, r.offset);
    if (heard < (runs.size() > 1 ? options.minCuesPerPart : options.minCuesHeard))
    {
      result.reason = Format("%.0f lines fall where the sound was heard: not enough yet", heard);
      return result;
    }
    const Peak p = PeakOf(CoarseScores(sums, f, r.from, r.to, range, false), -range, share);
    r.offset = p.offset;
    r.confidence = p.confidence;
    r.margin = p.margin;
    const double needed = runs.size() > 1 ? options.minPartConfidence : options.minConfidence;
    if (p.confidence < needed || p.margin < options.minMargin)
    {
      result.reason = Format("%.0f part(s): no shift stands out (confidence %.1f, margin %.1f)",
                             static_cast<double>(runs.size()), p.confidence, p.margin);
      return result;
    }
  }

  // 3. each part to the frame, on the starts of speech
  for (Run& r : runs)
    r.offset = Refine(sums, f, r.from, r.to, r.offset, options);
  // a file that is already in step (one part, the film's frame rate, a shift smaller than what the
  // match can tell from how subtitles are timed) is left as it is
  if (runs.size() == 1 && std::fabs(best.scale - 1.0) < 1e-9 &&
      std::llabs(runs.front().offset) * FRAME_MS < static_cast<int64_t>(options.inStepMs))
    runs.front().offset = 0;

  result.scale = best.scale;
  result.confidence = std::numeric_limits<double>::infinity();
  result.margin = std::numeric_limits<double>::infinity();
  for (const Run& r : runs)
  {
    result.confidence = std::min(result.confidence, r.confidence);
    result.margin = std::min(result.margin, r.margin);
    for (size_t i = r.from; i < r.to; ++i)
    {
      const size_t c = f.index[i];
      const double off = static_cast<double>(r.offset * FRAME_MS);
      result.startMs[c] = best.scale * cues[c].startMs + off;
      result.endMs[c] = best.scale * cues[c].endMs + off;
    }
    Part p;
    p.fileStartMs = cues[f.index[r.from]].startMs;
    p.cues = static_cast<int>(r.to - r.from);
    p.cuesHeard = CuesHeard(sums, f, r.from, r.to, r.offset);
    p.offsetMs = static_cast<double>(r.offset * FRAME_MS);
    p.confidence = r.confidence;
    result.parts.push_back(p);
    result.cuesHeard += p.cuesHeard;
  }
  // lines without a duration move with the line before them
  for (size_t c = 0; c < cues.size(); ++c)
  {
    if (std::llround(best.scale * cues[c].endMs / FRAME_MS) <=
        std::llround(best.scale * cues[c].startMs / FRAME_MS))
    {
      const double off = result.OffsetAt(cues[c].startMs);
      result.startMs[c] = best.scale * cues[c].startMs + off;
      result.endMs[c] = best.scale * cues[c].endMs + off;
    }
  }

  result.sure = true;
  const auto byOffset = [](const Part& a, const Part& b) { return a.offsetMs < b.offsetMs; };
  const bool rateIsOne = std::fabs(result.scale - 1.0) < 1e-9;
  if (result.parts.size() == 1 && result.parts.front().offsetMs == 0.0 && rateIsOne)
    result.reason = "in step with the speech already";
  else if (result.parts.size() == 1)
    result.reason = Format("one shift of %+.2f s", result.parts.front().offsetMs / 1000.0);
  else
    result.reason = Format(
        "%.0f parts, shifts from %+.2f s to %+.2f s", static_cast<double>(result.parts.size()),
        std::min_element(result.parts.begin(), result.parts.end(), byOffset)->offsetMs / 1000.0,
        std::max_element(result.parts.begin(), result.parts.end(), byOffset)->offsetMs / 1000.0);
  const std::string rate = DescribeScale(result.scale);
  if (!rate.empty())
    result.reason += ", timing from " + rate;
  return result;
}

double CSyncPolicy::LargestMove(const Alignment& a, const Alignment& b)
{
  if (a.startMs.size() != b.startMs.size())
    return std::numeric_limits<double>::infinity();
  double move = 0.0;
  for (size_t i = 0; i < a.startMs.size(); ++i)
    move = std::max(move, std::fabs(a.startMs[i] - b.startMs[i]));
  return move;
}

bool CSyncPolicy::Offer(const Alignment& alignment)
{
  if (!alignment.sure)
    return false;
  const bool agree = m_haveCandidate && LargestMove(alignment, m_candidate) <= AGREE_MS;
  m_candidate = alignment;
  m_haveCandidate = true;
  if (!agree)
    return false;
  if (m_haveApplied && LargestMove(alignment, m_applied) <= CHANGE_MS)
    return false;
  m_applied = alignment;
  m_haveApplied = true;
  return true;
}

void CSyncPolicy::Reset()
{
  m_candidate = Alignment();
  m_haveCandidate = false;
  m_applied = Alignment();
  m_haveApplied = false;
}

} // namespace KODI::SUBTITLES::SPEECH
