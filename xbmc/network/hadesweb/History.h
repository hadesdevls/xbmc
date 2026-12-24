/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/*!
 * \file
 * \brief Hades: what was changed from a phone, to go back and forth over it. Several changes of the same thing in a
 *        row, as a finger on a slider makes them, are one.
 */
namespace HADESWEB
{

struct Change
{
  int batch{0}; //!< changed together with those of the same number (not 0): they go back together too
  bool tried{false}; //!< a value of the picture only tried in this film (Op::TRY), not a setting
  std::string id;
  std::string before;
  std::string after;
};

class CHistory
{
public:
  static constexpr size_t MOST = 60;
  static constexpr int64_t SAME_MS = 2500;

  void Did(Change change, int64_t now)
  {
    if (change.before == change.after)
      return;
    m_changes.resize(m_at);
    if (m_at && !change.batch && !m_changes.back().batch && now - m_when < SAME_MS && m_changes.back().id == change.id && m_changes.back().tried == change.tried)
    {
      m_changes.back().after = std::move(change.after);
      // (back where it was: nothing was changed)
      if (m_changes.back().after == m_changes.back().before)
        m_changes.pop_back();
    }
    else
      m_changes.push_back(std::move(change));
    Ends(now);
  }

  //! Several that one finger moves at once, as it does with a colour on a wheel: a step, and the same one as the last
  //! where they are those of it and follow at once
  void DidTogether(std::vector<Change> changes, int64_t now)
  {
    const auto still = [](const Change& c) { return c.before == c.after; };
    m_changes.resize(m_at);
    const size_t n = changes.size(), from = m_at - std::min(n, m_at);
    const auto last = m_changes.begin() + static_cast<std::ptrdiff_t>(from);
    if (n && now - m_when < SAME_MS && last != m_changes.end() && last->batch && Steps(from, m_at) == 1 &&
        (!from || m_changes[from - 1].batch != last->batch) &&
        std::equal(last, m_changes.end(), changes.begin(), changes.end(),
                   [](const Change& a, const Change& b) { return a.id == b.id && a.tried == b.tried; }))
    {
      for (size_t i = 0; i < n; ++i)
        m_changes[from + i].after = std::move(changes[i].after);
      if (std::all_of(last, m_changes.end(), still))
        m_changes.erase(last, m_changes.end());
    }
    else if (!std::ranges::all_of(changes, still))
    {
      const int batch = Batch();
      for (Change& change : changes)
      {
        change.batch = batch;
        m_changes.push_back(std::move(change));
      }
    }
    Ends(now);
  }

  //! What comes next is a change of its own, also where it is of the same and follows at once
  void Apart() { m_when = NEVER; }
  //! Whether one can still go back, or again, to that value of it
  bool Names(std::string_view id, std::string_view value) const
  {
    return std::ranges::any_of(m_changes, [&](const Change& c) { return c.id == id && (c.before == value || c.after == value); });
  }

  //! For the next of those that are changed together
  int Batch() { return ++m_batch; }

  //! What to put back: their `before`, the last first; empty: there is nothing
  std::vector<Change> Back()
  {
    m_when = NEVER;
    std::vector<Change> out;
    while (m_at && (out.empty() || (out.back().batch && m_changes[m_at - 1].batch == out.back().batch)))
      out.push_back(m_changes[--m_at]);
    return out;
  }
  //! ... and again: their `after`
  std::vector<Change> Again()
  {
    m_when = NEVER;
    std::vector<Change> out;
    while (m_at < m_changes.size() && (out.empty() || (out.back().batch && m_changes[m_at].batch == out.back().batch)))
      out.push_back(m_changes[m_at++]);
    return out;
  }
  //! How many times one can go back, and again
  size_t Backs() const { return Steps(0, m_at); }
  size_t Agains() const { return Steps(m_at, m_changes.size()); }

  //! What was only tried is gone with its film, or kept: there is nothing of it to go back to
  void ForgetTried()
  {
    for (size_t i = m_changes.size(); i-- > 0;)
      if (m_changes[i].tried)
      {
        m_changes.erase(m_changes.begin() + static_cast<std::ptrdiff_t>(i));
        if (i < m_at)
          --m_at;
      }
  }
  void Clear()
  {
    m_changes.clear();
    m_at = 0;
  }

private:
  void Ends(int64_t now)
  {
    while (m_changes.size() > MOST)
    {
      // (never half of what was changed together)
      const int batch = m_changes.front().batch;
      do
        m_changes.erase(m_changes.begin());
      while (batch && !m_changes.empty() && m_changes.front().batch == batch);
    }
    m_at = m_changes.size();
    m_when = now;
  }
  size_t Steps(size_t from, size_t to) const
  {
    size_t steps = 0;
    for (size_t i = from; i < to; ++i)
      if (i == from || !m_changes[i].batch || m_changes[i].batch != m_changes[i - 1].batch)
        ++steps;
    return steps;
  }
  static constexpr int64_t NEVER = INT64_MIN / 2;
  std::vector<Change> m_changes;
  int m_batch{0};
  size_t m_at{0}; //!< those before it are done; the others, undone
  int64_t m_when{NEVER};
};

} // namespace HADESWEB
