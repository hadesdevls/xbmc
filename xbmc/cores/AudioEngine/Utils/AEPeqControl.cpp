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
Control::State Control::Get() const
{
  std::lock_guard lock(m_lock);
  return m_state;
}

std::vector<Path> Control::Paths()
{
  m_state.unusable = 0;
  const auto& [filters, on] = m_state.choice;
  if (!on || !filters || !m_state.output)
    return {};
  auto made = Prepare(filters->profile, filters->loweredDb, m_state.output->speakers,
                      m_state.output->sampleRate);
  if (const auto* failure = std::get_if<Failure>(&made))
  {
    m_state.unusable = failure->line;
    return {};
  }
  return std::get<std::vector<Path>>(std::move(made));
}

void Control::Offer()
{
  auto paths = Paths();
  // Without an output there is nothing to play. Opening one makes its own.
  if (!m_state.output)
    return;
  m_next = std::make_unique<Processor>(std::move(paths), m_state.output->sampleRate);
  m_pending.store(true, std::memory_order_release);
}

bool Control::Set(uint64_t session, Choice choice)
{
  std::lock_guard lock(m_lock);
  if (session != m_state.session)
    return false;
  m_state.previous = std::exchange(m_state.choice, std::move(choice));
  Offer();
  return true;
}

bool Control::Restore(uint64_t session, Choice choice)
{
  std::lock_guard lock(m_lock);
  if (session != m_state.session)
    return false;
  m_state.choice = std::move(choice);
  m_state.previous.reset();
  Offer();
  return true;
}

bool Control::Undo(uint64_t session)
{
  std::lock_guard lock(m_lock);
  if (session != m_state.session || !m_state.previous)
    return false;
  m_state.choice = *std::exchange(m_state.previous, std::nullopt);
  Offer();
  return true;
}

void Control::Leave()
{
  std::lock_guard lock(m_lock);
  ++m_state.session;
  m_state.choice = {};
  m_state.previous.reset();
  Offer();
}

void Control::Open(std::optional<Output> output, std::unique_ptr<Processor>& active)
{
  std::lock_guard lock(m_lock);
  if (output == m_state.output)
    return;
  m_state.output = std::move(output);
  m_next.reset();
  m_pending.store(false, std::memory_order_release);
  auto paths = Paths();
  active.reset();
  if (!paths.empty())
    active = std::make_unique<Processor>(std::move(paths), m_state.output->sampleRate);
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
