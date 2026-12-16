/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "TimelineMap.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <vector>

namespace KODI
{
namespace VIDEOPLAYER
{
namespace TIMELINE_MAP
{

/*!
 * \brief Hades: the jumps of the times of a file, found when it is opened, without reading all of it
 *
 * The map of the parts of a file (CTimelineMap) is filled by CVideoPlayer::CheckContinuity() as playback meets each
 * jump. A part not read yet is not in it: its times are unknown, and libavformat's duration of a transport or
 * program stream is the time between its first and last timestamps (estimate_timings_from_pts()), the length of one
 * part where the times start again (and a jump forward is counted as if it were played). So the player showed the
 * length of the last part, and a seek to a time past it ended the playback (CDVDDemuxFFmpeg::SeekTime(): beyond the
 * end, the input is closed).
 *
 * Scan() finds the jumps from a few positions of the file: the time of the first packet of one stream (the
 * reference) after each of them. Between two positions the time grows with the bytes at the rate of the file (the
 * median of all the spans); where it goes back, or differs from that rate by more than the time of the span (plus
 * a second), the span holds a jump, or a change of rate. The spans whose time goes back come first, then the others
 * by how much they differ. A span is halved, following the half that differs most (the differences of the halves
 * add up to that of the span), down to a few hundred kilobytes, which are read packet by packet: a jump is a step
 * of the times of the reference stream of more than a second between two packets, as CheckContinuity() has it.
 * A jump keeps its difference in the half that holds it; that of a change of rate shrinks with the span, and the
 * span is left when it has shrunk twice in a row (or, at the end, has no such step). What is too small to
 * show between two positions (a part shorter than their distance, two jumps that cancel out) is not found here,
 * and is put in the map when playback meets it, as before. A file of a few megabytes is read whole.
 */

//! a packet of the reference stream: its place in the file, its time and its duration (demuxer time, DVD time)
struct Packet
{
  int64_t pos;
  double dts;
  double duration;
};

//! a jump of the times: the part before it ends at end, the part after it starts at first (demuxer times, DVD
//! time) at the byte bytes
struct Jump
{
  double end;
  double first;
  int64_t bytes;
};

struct ScanLimits
{
  int samples = 32; //!< positions read first, evenly spread
  int maxReads = 160; //!< positions read in all (with the halving and the spans read whole)
  int64_t leafBytes = 512 * 1024; //!< a span this small is read packet by packet
  int64_t wholeBytes = 4 * 512 * 1024; //!< a file this small is read whole
};

struct Reader
{
  //! the first packet of the reference stream with a time at or after the byte \p pos (nothing: none, or an error)
  std::function<std::optional<Packet>(int64_t pos)> first;
  //! every packet of the reference stream with a time from the byte \p from on, until one beyond the byte \p to;
  //! false where it could not be read
  std::function<bool(int64_t from, int64_t to, const std::function<void(const Packet&)>& packet)>
      walk;
  //! true when the time for the scan is over
  std::function<bool()> expired;
};

struct ScanResult
{
  std::vector<Jump> jumps; //!< in the order of the file
  int reads = 0;
  bool complete = true; //!< false: stopped by the limits of reads or time, or by an error
};

//! the sum of the jumps: the duration from the first and the last timestamps less this is the time of the parts
inline double Gap(const std::vector<Jump>& jumps)
{
  double gap = 0.0;
  for (const Jump& j : jumps)
    gap += j.first - j.end;
  return gap;
}

class CTimelineScan
{
public:
  CTimelineScan(const Reader& reader, const ScanLimits& limits) : m_reader(reader), m_limits(limits)
  {
  }

  ScanResult Scan(int64_t begin, int64_t end)
  {
    m_result = {};
    m_rate = 0.0;
    if (end <= begin)
      return m_result;

    if (end - begin <= m_limits.wholeBytes)
    {
      Walk(begin, end);
      return Finish();
    }

    std::vector<Packet> samples;
    const int n = std::max(m_limits.samples, 2);
    for (int k = 0; k <= n && Allowed(); ++k)
    {
      const int64_t pos = k < n ? begin + (end - begin) / n * k : end - m_limits.leafBytes;
      const auto p = Read(pos);
      if (p && (samples.empty() || p->pos > samples.back().pos))
        samples.push_back(*p);
    }

    // the rate of the file: the median of the spans whose time grows
    std::vector<double> rates;
    for (std::size_t i = 0; i + 1 < samples.size(); ++i)
    {
      const double dt = samples[i + 1].dts - samples[i].dts;
      if (dt > 0.0)
        rates.push_back(static_cast<double>(samples[i + 1].pos - samples[i].pos) / dt);
    }
    if (!rates.empty())
    {
      std::nth_element(rates.begin(), rates.begin() + rates.size() / 2, rates.end());
      m_rate = rates[rates.size() / 2];
    }

    // the spans that hold a jump: those whose time goes back first (certain), then the others by how much they
    // differ from the rate, so that the limits are spent where a jump is likeliest
    std::vector<std::pair<double, std::size_t>> order;
    for (std::size_t i = 0; i + 1 < samples.size(); ++i)
    {
      const Packet& a = samples[i];
      const Packet& b = samples[i + 1];
      if (!Differs(a, b))
        continue;
      const double expected = m_rate > 0.0 ? static_cast<double>(b.pos - a.pos) / m_rate : 0.0;
      const double strength = b.dts - a.dts < -SAME_JUMP
                                  ? std::numeric_limits<double>::infinity()
                                  : std::fabs(Residual(a, b)) / (expected + SAME_JUMP);
      order.emplace_back(strength, i);
    }
    std::stable_sort(order.begin(), order.end(),
                     [](const auto& x, const auto& y) { return x.first > y.first; });
    for (const auto& [strength, i] : order)
      Locate(samples[i], samples[i + 1]);
    return Finish();
  }

  //! the difference of the time of a span from the time its bytes take at the rate of the file (DVD time)
  double Residual(const Packet& a, const Packet& b) const
  {
    const double dt = b.dts - a.dts;
    return m_rate > 0.0 ? dt - static_cast<double>(b.pos - a.pos) / m_rate : 0.0;
  }

  bool Differs(const Packet& a, const Packet& b) const
  {
    const double dt = b.dts - a.dts;
    if (dt < -SAME_JUMP)
      return true;
    if (m_rate <= 0.0)
      return false;
    const double expected = static_cast<double>(b.pos - a.pos) / m_rate;
    return std::fabs(dt - expected) > expected + SAME_JUMP;
  }

private:
  bool Allowed()
  {
    if (m_result.reads >= m_limits.maxReads || (m_reader.expired && m_reader.expired()))
    {
      m_result.complete = false;
      return false;
    }
    return true;
  }

  std::optional<Packet> Read(int64_t pos)
  {
    ++m_result.reads;
    return m_reader.first(pos);
  }

  // A jump keeps its difference from the rate in the half that holds it, however small the span gets; a change
  // of rate (a slow scene, a still) has a difference that shrinks with the span: where it has fallen by more than
  // DECAY twice in a row, the span holds no jump, and is left.
  static constexpr double DECAY = 0.6;

  void Locate(Packet a, Packet b)
  {
    double residual = std::fabs(Residual(a, b));
    int decays = 0;
    while (b.pos - a.pos > m_limits.leafBytes)
    {
      if (!Allowed())
        return;
      const auto m = Read(a.pos + (b.pos - a.pos) / 2);
      if (!m || m->pos <= a.pos || m->pos >= b.pos)
        break;
      const double left = std::fabs(Residual(a, *m));
      const double right = std::fabs(Residual(*m, b));
      const bool leftDiffers = Differs(a, *m) && (left >= DECAY * residual || m->dts < a.dts);
      const bool rightDiffers = Differs(*m, b) && (right >= DECAY * residual || b.dts < m->dts);
      if (leftDiffers && rightDiffers)
      {
        Locate(a, *m);
        Locate(*m, b);
        return;
      }
      const bool toLeft = leftDiffers || (!rightDiffers && left >= right);
      const double next = toLeft ? left : right;
      const bool back = toLeft ? m->dts < a.dts - SAME_JUMP : b.dts < m->dts - SAME_JUMP;
      if (!back && next < DECAY * residual)
      {
        if (++decays >= 2)
          return;
      }
      else
        decays = 0;
      residual = next;
      if (toLeft)
        b = *m;
      else
        a = *m;
    }
    if (Allowed())
      Walk(a.pos, b.pos);
  }

  void Walk(int64_t from, int64_t to)
  {
    ++m_result.reads;
    double previousEnd = 0.0;
    bool havePrevious = false;
    const bool read = m_reader.walk(
        from, to,
        [&](const Packet& p)
        {
          if (havePrevious && (p.dts > previousEnd + SAME_JUMP || p.dts + SAME_JUMP < previousEnd))
            m_result.jumps.push_back({previousEnd, p.dts, p.pos});
          previousEnd = p.dts + std::max(p.duration, 0.0);
          havePrevious = true;
        });
    if (!read)
      m_result.complete = false;
  }

  ScanResult Finish()
  {
    auto& j = m_result.jumps;
    std::sort(j.begin(), j.end(), [](const Jump& x, const Jump& y) { return x.bytes < y.bytes; });
    // the same jump read twice (two spans that meet); two jumps with the same times (a file whose times start
    // again from the same value more than once) are told by their place
    j.erase(std::unique(j.begin(), j.end(),
                        [](const Jump& x, const Jump& y) { return x.bytes == y.bytes; }),
            j.end());
    return m_result;
  }

  const Reader& m_reader;
  ScanLimits m_limits;
  ScanResult m_result;
  double m_rate = 0.0; //!< bytes per DVD time unit
};

} // namespace TIMELINE_MAP
} // namespace VIDEOPLAYER
} // namespace KODI
