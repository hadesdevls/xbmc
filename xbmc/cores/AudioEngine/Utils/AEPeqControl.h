/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEPeqImport.h"
#include "AEPeqProcessor.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>

namespace AE::PEQ
{
struct Choice
{
  std::shared_ptr<const Filters> filters;
  bool on{false};
  bool operator==(const Choice&) const = default;
};

struct Output
{
  unsigned int sampleRate;
  std::vector<AEChannel> speakers;
  bool operator==(const Output&) const = default;
};

// The filters that one user chose, for every PCM output that opens meanwhile.
// The mixer takes each version ready to play. It never waits for this lock.
class Control
{
public:
  struct State
  {
    uint64_t session{1}; // Another one after each Leave().
    Choice choice;
    std::optional<Choice> previous; // What Undo() goes back to.
    std::optional<Output> output; // None without PCM, also during passthrough.
    size_t unusable{0}; // The line of the filter that keeps the choice from this output.
  };
  State Get() const;

  // False, and nothing changes, if that session has ended.
  bool Set(uint64_t session, Choice choice);
  // The same for what the user chose another day. There is nothing to undo.
  bool Restore(uint64_t session, Choice choice);
  bool Undo(uint64_t session);
  // The user has gone. Nothing that was started for this one can be set later.
  void Leave();

  // Engine thread, while the output is set up and nothing plays.
  void Open(std::optional<Output> output, std::unique_ptr<Processor>& active);
  // Engine thread.
  bool Pending() const { return m_pending.load(std::memory_order_acquire); }
  // Between two blocks. While a program plays, the change is a short fade, and
  // the next one waits for its end.
  void Exchange(std::unique_ptr<Processor>& active, bool playing);

private:
  std::vector<Path> Paths();
  void Offer();
  mutable std::mutex m_lock;
  State m_state;
  // The version to play next. After the exchange, the one that is not needed
  // any more waits here for another thread to destroy it.
  std::unique_ptr<Processor> m_next;
  std::atomic<bool> m_pending{false};
};
} // namespace AE::PEQ
