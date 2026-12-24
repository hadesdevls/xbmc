/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEChannelData.h"

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace AE::SOUND
{
template<class Content>
struct Choice
{
  std::shared_ptr<const Content> filters;
  bool on{false};
  bool operator==(const Choice&) const = default;
};

struct Output
{
  unsigned int sampleRate;
  std::vector<AEChannel> speakers;
  bool operator==(const Output&) const = default;
};

// Where the sound goes: what makes one output another (OutputKey(), AEPeqOutput.h)
// and its name for people. No key: it is not known, and it cannot have its own.
struct Place
{
  std::string key;
  std::string name;
  bool operator==(const Place&) const = default;
};

// What one user chose: the general one, which every PCM output plays, and that of
// an output that has its own. The mixer takes each version ready to play. It never
// waits for this lock.
//
// There is one for each thing that the user can put in the way of the sound, and
// Kind says which: Content is what is chosen, Processor plays it, and Make() gets
// the version for an output ready, or the one that leaves the sound as it is.
template<class Kind>
class Control
{
public:
  using Choice = SOUND::Choice<typename Kind::Content>;
  using Processor = typename Kind::Processor;
  using Own = std::map<std::string, Choice>; // By the key of the output.
  struct State
  {
    uint64_t session{1}; // Another one after each Leave().
    Choice choice; // What this output plays: its own, or the general one.
    bool own{false}; // It is its own.
    bool others{false}; // Some output has its own, this one or another.
    std::optional<Choice> previous; // What this output plays after Undo().
    Place place; // The last one known, also without PCM.
    std::optional<Output> output; // None without PCM, also during passthrough.
    // Whose the choice is: the key of this output, or nothing for the general one.
    std::string Whose() const { return own ? place.key : std::string(); }
  };
  State Get() const;
  // What the output with this key plays, or will play when it opens.
  Choice For(const std::string& key) const;

  // What changed, for whoever saves it. A choice without filters: that one has
  // none any more, and an output without its own plays the general one.
  struct Change
  {
    std::string whose;
    Choice choice;
  };
  // What is left to do until a change is heard. The correction of a room can take half a
  // second, and whoever draws the picture asks how things are meanwhile: nothing waits for it.
  struct Work
  {
    uint64_t number; // The last one is the one that is heard.
    Choice choice;
    Output output;
    std::unique_ptr<Processor> Make() const
    {
      return Kind::Make(choice.on ? choice.filters.get() : nullptr, output);
    }
  };
  // Of whoever cannot wait: with a place for it, a change leaves it there, and is heard after
  // Offer() on another thread.
  using Later = std::optional<Work>;
  void Offer(const Later& work);

  // Nothing, and nothing changes, if that session has ended. Without a name, it is
  // for whichever plays at that moment. A dialog says whose filters it showed.
  std::optional<Change> Set(uint64_t session, Choice choice);
  // Further steps of one change, such as a level that moves with the remote: Undo()
  // goes back to before the first.
  std::optional<Change> Set(uint64_t session,
                            const std::string& whose,
                            Choice choice,
                            bool further = false,
                            Later* later = nullptr);
  // The last change of what the output with this key plays, or of this output.
  std::optional<Change> Undo(uint64_t session);
  std::optional<Change> Undo(uint64_t session, const std::string& key, Later* later = nullptr);
  // What the user chose another day. There is nothing to undo.
  bool Restore(uint64_t session, Choice general, Own own = {});
  // The user has gone. Nothing that was started for this one can be set later.
  void Leave();

  // Engine thread, while the output is set up and nothing plays. No place: the same.
  void Open(std::optional<Output> output,
            std::unique_ptr<Processor>& active,
            std::optional<Place> place = {});
  // Engine thread, at any time: the output stays open, and who is there is another
  // one or is known now (the display of an HDMI output that has just turned on).
  void Move(Place place);
  // Engine thread.
  bool Pending() const { return m_pending.load(std::memory_order_acquire); }
  // Between two blocks. While a program plays, the change is a short fade, and
  // the next one waits for its end.
  void Exchange(std::unique_ptr<Processor>& active, bool playing);

private:
  // One choice and the one before it. An output without filters here has none of its own.
  struct Kept
  {
    Choice choice;
    std::optional<Choice> previous;
    uint64_t turn{0}; // Of the last change, to undo the newest first.
  };
  bool Owns(const std::string& key) const;
  const Choice& Of(const std::string& key) const
  {
    return Owns(key) ? m_own.at(key).choice : m_general.choice;
  }
  Choice Played() const { return Of(m_place.key); }
  // Whose last change Undo() takes back for that output. Nothing: there is none.
  std::optional<std::string> Newest(const std::string& key) const;
  Change Keep(const std::string& whose, Choice choice, bool further = false);
  // Without an output there is nothing to play. Opening one makes its own.
  std::optional<Work> Wanted()
  {
    ++m_work;
    return m_output ? std::optional(Work{m_work, Played(), *m_output}) : std::nullopt;
  }

  mutable std::mutex m_lock;
  uint64_t m_session{1};
  uint64_t m_turn{0};
  uint64_t m_work{0}; // The number of the last one. Those before it are for nobody.
  Kept m_general;
  std::map<std::string, Kept> m_own;
  Place m_place;
  std::optional<Output> m_output;
  // The version to play next. After the exchange, the one that is not needed
  // any more waits here for another thread to destroy it.
  std::unique_ptr<Processor> m_next;
  std::atomic<bool> m_pending{false};
};

template<class Kind>
bool Control<Kind>::Owns(const std::string& key) const
{
  const auto own = m_own.find(key);
  return own != m_own.end() && own->second.choice.filters;
}

template<class Kind>
typename Control<Kind>::Choice Control<Kind>::For(const std::string& key) const
{
  std::lock_guard lock(m_lock);
  return Of(key);
}

template<class Kind>
std::optional<std::string> Control<Kind>::Newest(const std::string& key) const
{
  const auto own = m_own.find(key);
  const bool here = own != m_own.end() && own->second.previous;
  // A change of the general one is not heard here while this output has its own.
  if (here && (Owns(key) || !m_general.previous || own->second.turn > m_general.turn))
    return key;
  return !Owns(key) && m_general.previous ? std::optional<std::string>("") : std::nullopt;
}

template<class Kind>
typename Control<Kind>::State Control<Kind>::Get() const
{
  std::lock_guard lock(m_lock);
  State state{m_session, Played(), Owns(m_place.key), false, {}, m_place, m_output};
  for (const auto& [key, kept] : m_own)
    state.others |= kept.choice.filters != nullptr;
  if (const auto whose = Newest(m_place.key))
  {
    state.previous = whose->empty() ? m_general.previous : m_own.at(*whose).previous;
    if (!whose->empty() && !state.previous->filters)
      state.previous = m_general.choice;
  }
  return state;
}

template<class Kind>
void Control<Kind>::Offer(const Later& work)
{
  if (!work)
    return;
  auto made = work->Make();
  std::lock_guard lock(m_lock);
  if (work->number != m_work)
    return;
  std::swap(m_next, made);
  m_pending.store(true, std::memory_order_release);
}

template<class Kind>
typename Control<Kind>::Change Control<Kind>::Keep(const std::string& whose,
                                                   Choice choice,
                                                   bool further)
{
  // An output cannot have one of its own that is nothing.
  if (!whose.empty() && !choice.filters)
    choice.on = false;
  Kept& kept = whose.empty() ? m_general : m_own[whose];
  auto previous = std::exchange(kept.choice, choice);
  if (!further || !kept.previous)
    kept.previous = std::move(previous);
  kept.turn = ++m_turn;
  return {whose, std::move(choice)};
}

template<class Kind>
std::optional<typename Control<Kind>::Change> Control<Kind>::Set(uint64_t session, Choice choice)
{
  std::unique_lock lock(m_lock);
  if (session != m_session)
    return {};
  auto change = Keep(Owns(m_place.key) ? m_place.key : std::string(), std::move(choice));
  const auto work = Wanted();
  lock.unlock();
  Offer(work);
  return change;
}

template<class Kind>
std::optional<typename Control<Kind>::Change> Control<Kind>::Set(uint64_t session,
                                                                 const std::string& whose,
                                                                 Choice choice,
                                                                 bool further,
                                                                 Later* later)
{
  std::unique_lock lock(m_lock);
  if (session != m_session)
    return {};
  const auto before = Played();
  auto change = Keep(whose, std::move(choice), further);
  // Or the filters are of an output that is not open now, or that this one does not play.
  auto work = Played() != before ? Wanted() : std::nullopt;
  lock.unlock();
  if (later)
    *later = std::move(work);
  else
    Offer(work);
  return change;
}

template<class Kind>
std::optional<typename Control<Kind>::Change> Control<Kind>::Undo(uint64_t session)
{
  return Undo(session, Get().place.key);
}

template<class Kind>
std::optional<typename Control<Kind>::Change> Control<Kind>::Undo(uint64_t session,
                                                                  const std::string& key,
                                                                  Later* later)
{
  std::unique_lock lock(m_lock);
  const auto whose = Newest(key);
  if (session != m_session || !whose)
    return {};
  const auto before = Played();
  Kept& kept = whose->empty() ? m_general : m_own.at(*whose);
  kept.choice = *std::exchange(kept.previous, std::nullopt);
  const Change change{*whose, kept.choice};
  auto work = Played() != before ? Wanted() : std::nullopt;
  lock.unlock();
  if (later)
    *later = std::move(work);
  else
    Offer(work);
  return change;
}

template<class Kind>
bool Control<Kind>::Restore(uint64_t session, Choice general, Own own)
{
  std::unique_lock lock(m_lock);
  if (session != m_session)
    return false;
  m_general = {std::move(general), {}, 0};
  m_own.clear();
  for (auto& [key, choice] : own)
    m_own[key] = {std::move(choice), {}, 0};
  const auto work = Wanted();
  lock.unlock();
  Offer(work);
  return true;
}

template<class Kind>
void Control<Kind>::Leave()
{
  std::unique_lock lock(m_lock);
  ++m_session;
  m_general = {};
  m_own.clear();
  const auto work = Wanted();
  lock.unlock();
  Offer(work);
}

template<class Kind>
void Control<Kind>::Open(std::optional<Output> output,
                         std::unique_ptr<Processor>& active,
                         std::optional<Place> place)
{
  std::unique_lock lock(m_lock);
  const auto before = Played();
  if (place)
    m_place = std::move(*place);
  if (output == m_output && Played() == before)
    return;
  m_output = std::move(output);
  m_next.reset();
  m_pending.store(false, std::memory_order_release);
  const auto work = Wanted();
  lock.unlock();
  // (what somebody chooses from here on waits for the next block, as always)
  active.reset();
  if (work && work->choice.on && work->choice.filters)
    active = work->Make();
}

template<class Kind>
void Control<Kind>::Move(Place place)
{
  std::unique_lock lock(m_lock);
  const auto before = Played();
  m_place = std::move(place);
  const auto work = Played() != before ? Wanted() : std::nullopt;
  lock.unlock();
  Offer(work);
}

template<class Kind>
void Control<Kind>::Exchange(std::unique_ptr<Processor>& active, bool playing)
{
  if (playing && active && active->Fading())
    return;
  std::unique_lock lock(m_lock, std::try_to_lock);
  if (!lock.owns_lock() || !Pending())
    return;
  auto previous = std::exchange(active, std::move(m_next));
  m_next = active->Follow(std::move(previous), playing);
  m_pending.store(false, std::memory_order_release);
}
} // namespace AE::SOUND
