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
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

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

// Where the sound goes: what makes one output another (OutputKey(), AEPeqOutput.h)
// and its name for people. No key: it is not known, and it cannot have its own.
struct Place
{
  std::string key;
  std::string name;
  bool operator==(const Place&) const = default;
};

// The filters that one user chose: the general ones, which every PCM output plays,
// and those of an output that has its own. The mixer takes each version ready to
// play. It never waits for this lock.
class Control
{
public:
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

  // What changed, for whoever saves it. A choice without filters: that one has
  // none any more, and an output without its own plays the general one.
  struct Change
  {
    std::string whose;
    Choice choice;
  };
  // Nothing, and nothing changes, if that session has ended. Without a name, it is
  // for whichever plays at that moment. A dialog says whose filters it showed.
  std::optional<Change> Set(uint64_t session, Choice choice);
  std::optional<Change> Set(uint64_t session, const std::string& whose, Choice choice);
  // The last change of what the output with this key plays, or of this output.
  std::optional<Change> Undo(uint64_t session);
  std::optional<Change> Undo(uint64_t session, const std::string& key);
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
  Choice Played() const { return Owns(m_place.key) ? m_own.at(m_place.key).choice : m_general.choice; }
  // Whose last change Undo() takes back for that output. Nothing: there is none.
  std::optional<std::string> Newest(const std::string& key) const;
  Change Keep(const std::string& whose, Choice choice);
  std::vector<Path> Paths() const;
  void Offer();
  mutable std::mutex m_lock;
  uint64_t m_session{1};
  uint64_t m_turn{0};
  Kept m_general;
  std::map<std::string, Kept> m_own;
  Place m_place;
  std::optional<Output> m_output;
  // The version to play next. After the exchange, the one that is not needed
  // any more waits here for another thread to destroy it.
  std::unique_ptr<Processor> m_next;
  std::atomic<bool> m_pending{false};
};
} // namespace AE::PEQ
