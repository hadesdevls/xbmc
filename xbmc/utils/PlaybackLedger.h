/*
 *  Copyright (C) 2026 Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace KODI::UTILS::LEDGER
{

//! What is looked at, twice a second
struct Sample
{
  double now = 0.0; //!< seconds of a steady clock
  int64_t film = 0; //!< the time of the video, ms
  unsigned int video = 0; //!< its number: another one begins again
  bool steady = false; //!< it plays at normal speed and is not seeking
  bool buffering = false; //!< the player waits for data
  unsigned int seeks = 0; //!< the seeks and changes of stream so far
  int dropped = 0; //!< pictures dropped by the player, since the video began
  int skipped = 0; //!< ... and skipped by its renderer
  unsigned int outOfData = 0; //!< the times that it ran out of data
  unsigned int resyncs = 0; //!< the times that sound and picture were synchronised again
  bool layerMissing = false; //!< the enhancement layer of the picture could not be drawn
  std::string output; //!< what goes out, in words; empty: not known now
};

enum class What
{
  LOST, //!< pictures lost in steady playback; count: how many
  OUT_OF_DATA,
  RESYNC,
  LAYER,
  OUTPUT //!< text: what goes out since then
};

struct Entry
{
  What what;
  int64_t film; //!< when it began, in the time of the video, ms
  int count = 1;
  std::string text;
};

/*!
 * \brief What happened to a video since it began, each thing with its time
 *
 * The counters of the player count from its start, and it loses pictures by design at a start, a
 * seek, a pause, a change of mode and while it waits for data. Those are no fault of anything, so
 * what is lost then, and for SETTLE_S after it, is not an event; what steady playback loses is.
 * At the start the display also changes its mode, and the queues fill: START_S of playback. What is
 * lost in those moments while the video plays is counted apart (Early()), so that a page can say
 * that it was then. What a seek itself leaves out was never to be shown, and is not counted.
 * Pictures lost close together are one event. The first output that settles is where the video
 * began, and only another one after it is a change.
 */
class CLedger
{
public:
  static constexpr double SETTLE_S = 5.0;
  static constexpr double START_S = 15.0;
  static constexpr double GAP_S = 3.0; //!< the interface was not drawn: settle again
  static constexpr double TOGETHER_S = 10.0;
  static constexpr size_t MAX_ENTRIES = 100;

  void Take(const Sample& s)
  {
    if (!m_last || s.video != m_last->video)
    {
      *this = CLedger();
      m_settledAt = s.now + SETTLE_S;
      m_last = s;
      return;
    }
    const Sample& last = *m_last;
    const bool wasSettled = s.now >= m_settledAt;
    // (told before what a seek of the player's own does to the rest: a new synchronisation is one)
    if (s.outOfData > last.outOfData && wasSettled && s.seeks == last.seeks)
    {
      const int times = static_cast<int>(s.outOfData - last.outOfData);
      m_outOfData += times;
      Add({What::OUT_OF_DATA, last.film, times, {}});
    }
    if (s.resyncs > last.resyncs && wasSettled)
      Add({What::RESYNC, last.film, static_cast<int>(s.resyncs - last.resyncs), {}});
    if (s.layerMissing && !last.layerMissing && wasSettled)
      Add({What::LAYER, s.film, 1, {}});

    const double gap = s.now - last.now;
    if (!s.steady || s.buffering || s.seeks != last.seeks || gap > GAP_S || gap < 0.0 ||
        s.dropped < last.dropped || s.skipped < last.skipped)
      m_settledAt = s.now + SETTLE_S;
    else
    {
      m_playedS += gap;
      const int lost = s.dropped - last.dropped + s.skipped - last.skipped;
      if (lost > 0 && (!wasSettled || m_playedS < START_S))
        m_early += lost;
      else if (lost > 0)
      {
        m_lost += lost;
        if (!m_entries.empty() && m_entries.back().what == What::LOST &&
            s.now - m_lostAt < TOGETHER_S)
          m_entries.back().count += lost;
        else
          Add({What::LOST, last.film, lost, {}});
        m_lostAt = s.now;
      }
    }

    if (!s.output.empty() && s.output != m_output)
    {
      if (s.output != m_newOutput)
      {
        m_newOutput = s.output;
        m_newOutputAt = s.now;
        m_newOutputFilm = s.film;
      }
      else if (s.now - m_newOutputAt >= SETTLE_S)
      {
        if (!m_output.empty())
          Add({What::OUTPUT, m_newOutputFilm, 1, s.output});
        m_output = s.output;
      }
    }
    else
      m_newOutput.clear();
    m_last = s;
  }

  const std::vector<Entry>& Entries() const { return m_entries; }
  //! pictures lost with the video under way
  int Lost() const { return m_lost; }
  //! ... and, apart from those, at the start or just after a seek or a pause
  int Early() const { return m_early; }
  int LostInAll() const { return m_lost + m_early; }
  int OutOfData() const { return m_outOfData; }
  //! seconds played at normal speed
  double Played() const { return m_playedS; }

private:
  void Add(Entry entry)
  {
    if (m_entries.size() >= MAX_ENTRIES)
      m_entries.erase(m_entries.begin());
    m_entries.push_back(std::move(entry));
  }

  std::optional<Sample> m_last;
  std::vector<Entry> m_entries;
  double m_settledAt = 0.0;
  double m_playedS = 0.0;
  double m_lostAt = 0.0;
  int m_lost = 0;
  int m_early = 0;
  int m_outOfData = 0;
  std::string m_output;
  std::string m_newOutput;
  double m_newOutputAt = 0.0;
  int64_t m_newOutputFilm = 0;
};

} // namespace KODI::UTILS::LEDGER
