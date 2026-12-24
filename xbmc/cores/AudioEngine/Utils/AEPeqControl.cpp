/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AEPeqControl.h"

namespace AE::PEQ
{
bool Control::Owns(const std::string& key) const
{
  const auto own = m_own.find(key);
  return own != m_own.end() && own->second.choice.filters;
}

std::optional<std::string> Control::Newest(const std::string& key) const
{
  const auto own = m_own.find(key);
  const bool here = own != m_own.end() && own->second.previous;
  // A change of the general one is not heard here while this output has its own.
  if (here && (Owns(key) || !m_general.previous || own->second.turn > m_general.turn))
    return key;
  return !Owns(key) && m_general.previous ? std::optional<std::string>("") : std::nullopt;
}

Control::State Control::Get() const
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

std::vector<Path> Control::Paths() const
{
  const auto [filters, on] = Played();
  if (!on || !filters || !m_output)
    return {};
  return Prepare(filters->profile, filters->loweredDb, m_output->speakers, m_output->sampleRate);
}

void Control::Offer()
{
  auto paths = Paths();
  // Without an output there is nothing to play. Opening one makes its own.
  if (!m_output)
    return;
  m_next = std::make_unique<Processor>(std::move(paths), m_output->sampleRate);
  m_pending.store(true, std::memory_order_release);
}

Control::Change Control::Keep(const std::string& whose, Choice choice)
{
  // An output cannot have one of its own that is nothing.
  if (!whose.empty() && !choice.filters)
    choice.on = false;
  Kept& kept = whose.empty() ? m_general : m_own[whose];
  kept.previous = std::exchange(kept.choice, choice);
  kept.turn = ++m_turn;
  return {whose, std::move(choice)};
}

std::optional<Control::Change> Control::Set(uint64_t session, Choice choice)
{
  std::lock_guard lock(m_lock);
  if (session != m_session)
    return {};
  auto change = Keep(Owns(m_place.key) ? m_place.key : std::string(), std::move(choice));
  Offer();
  return change;
}

std::optional<Control::Change> Control::Set(uint64_t session,
                                            const std::string& whose,
                                            Choice choice)
{
  std::lock_guard lock(m_lock);
  if (session != m_session)
    return {};
  const auto before = Played();
  auto change = Keep(whose, std::move(choice));
  // The filters of an output that is not open now, or that this one does not play.
  if (Played() != before)
    Offer();
  return change;
}

std::optional<Control::Change> Control::Undo(uint64_t session)
{
  return Undo(session, Get().place.key);
}

std::optional<Control::Change> Control::Undo(uint64_t session, const std::string& key)
{
  std::lock_guard lock(m_lock);
  const auto whose = Newest(key);
  if (session != m_session || !whose)
    return {};
  const auto before = Played();
  Kept& kept = whose->empty() ? m_general : m_own.at(*whose);
  kept.choice = *std::exchange(kept.previous, std::nullopt);
  if (Played() != before)
    Offer();
  return Change{*whose, kept.choice};
}

bool Control::Restore(uint64_t session, Choice general, Own own)
{
  std::lock_guard lock(m_lock);
  if (session != m_session)
    return false;
  m_general = {std::move(general), {}, 0};
  m_own.clear();
  for (auto& [key, choice] : own)
    m_own[key] = {std::move(choice), {}, 0};
  Offer();
  return true;
}

void Control::Leave()
{
  std::lock_guard lock(m_lock);
  ++m_session;
  m_general = {};
  m_own.clear();
  Offer();
}

void Control::Open(std::optional<Output> output,
                   std::unique_ptr<Processor>& active,
                   std::optional<Place> place)
{
  std::lock_guard lock(m_lock);
  const auto before = Played();
  if (place)
    m_place = std::move(*place);
  if (output == m_output && Played() == before)
    return;
  m_output = std::move(output);
  m_next.reset();
  m_pending.store(false, std::memory_order_release);
  auto paths = Paths();
  active.reset();
  if (!paths.empty())
    active = std::make_unique<Processor>(std::move(paths), m_output->sampleRate);
}

void Control::Move(Place place)
{
  std::lock_guard lock(m_lock);
  const auto before = Played();
  m_place = std::move(place);
  if (Played() != before)
    Offer();
}

void Control::Exchange(std::unique_ptr<Processor>& active, bool playing)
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
} // namespace AE::PEQ
