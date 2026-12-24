/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AEPeqImport.h"

#include <istream>
#include <string>

namespace AE::PEQ
{
Import::Import(Output output, const Limits& limits) : m_output(std::move(output)), m_limits(limits)
{
}

Import::Candidate::Candidate(std::stop_token token, Preview view)
  : m_token(std::move(token)), m_view(std::make_shared<const Preview>(std::move(view)))
{
}

Import::Result Import::Load(std::istream& input, uint64_t length) const
{
  const auto stop = m_cancel.get_token();
  if (stop.stop_requested())
    return DesignError{DesignError::Reason::CANCELLED, AE_CH_NULL, 0};
  if (m_started.test_and_set(std::memory_order_relaxed))
    return InputError::ALREADY_READ;
  if (length > MAX_BYTES)
    return InputError::TOO_LARGE;
  if (!input.good())
    return InputError::UNREADABLE;

  // A prefix can be a perfectly valid profile. Require the complete file
  // and probe one more byte, even when the reported size equals the limit.
  std::string text(static_cast<size_t>(length) + 1, '\0');
  try
  {
    input.read(text.data(), static_cast<std::streamsize>(text.size()));
  }
  catch (const std::ios_base::failure&)
  {
    if (!input.eof() || input.bad())
      return InputError::UNREADABLE;
  }
  if (input.bad())
    return InputError::UNREADABLE;
  if (!input.eof())
    return InputError::EXTRA_DATA;
  if (input.gcount() != static_cast<std::streamsize>(length))
    return InputError::SHORT_READ;

  text.pop_back();
  auto result = Prepare(text, m_output.layout, m_output.sampleRate, m_limits, stop);
  if (auto* failure = std::get_if<Failure>(&result))
    return *failure;
  if (auto* failure = std::get_if<DesignError>(&result))
    return *failure;
  return Candidate(stop, std::get<Preview>(std::move(result)));
}

void Selection::Bind(std::optional<Output> output)
{
  if (output && (output->account < 0 || !output->opening || !output->sampleRate ||
                 output->layout.empty()))
    output.reset();
  if (m_output == output)
    return;
  Cancel();
  m_output = std::move(output);
  m_current.reset();
  m_previous.reset();
  m_canUndo = false;
}

Selection::Ticket Selection::Begin(const Limits& limits)
{
  Cancel();
  if (!m_output)
    return {};
  m_pending.reset(new Import(*m_output, limits));
  return m_pending;
}

bool Selection::Pending(const Ticket& ticket) const
{
  return ticket && ticket == m_pending;
}

void Selection::Cancel()
{
  if (m_pending)
  {
    m_pending->m_cancel.request_stop();
    m_pending.reset();
  }
}

bool Selection::Cancel(const Ticket& ticket)
{
  if (!Pending(ticket))
    return false;
  Cancel();
  return true;
}

bool Selection::Confirm(const Import::Candidate& candidate)
{
  if (!m_pending || !candidate.m_view || m_pending->m_cancel.get_token() != candidate.m_token)
    return false;
  Cancel();
  m_previous = std::move(m_current);
  m_current = candidate.m_view;
  m_canUndo = true;
  return true;
}

bool Selection::Disable()
{
  Cancel();
  if (!m_current)
    return false;
  m_previous = std::move(m_current);
  m_canUndo = true;
  return true;
}

bool Selection::Undo()
{
  Cancel();
  if (!m_canUndo)
    return false;
  m_current = std::move(m_previous);
  m_canUndo = false;
  return true;
}
} // namespace AE::PEQ
