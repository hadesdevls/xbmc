/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <atomic>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{
namespace MONITOR_CONFIRM
{

/*!
 * \brief Whether a monitor that the next start of Kodi takes is kept
 *
 * Kodi's question to keep a change of the Monitor setting, with its countdown, follows a change
 * that Kodi makes while it runs. A change that only a start of Kodi takes (a monitor of another
 * graphics card, or one that cannot be moved to while Kodi runs, now or later) is out of its
 * reach: a display that shows nothing was found out after the start, with nothing to undo it, the
 * reason why LibreELEC hides the setting on GBM.
 *
 * Every change that leaves the setting naming a display that the next start would use instead of
 * the one Kodi shows itself on is noted down (Arm(), ArmsFor()). What is noted down says, for the
 * next start, which value of the setting it uses (the stage): the monitor chosen, then the one of
 * before, then Default. Each start moves the stage on before it chooses its output (AtBegin()),
 * so that a start that ends before anything is shown (a driver that fails on that card) does not
 * take the same display again (where that cannot be noted down, the start uses the next value:
 * Unwritten()); only a yes to the question of that start ("Keep this monitor?", with a
 * countdown) keeps it. What is not answered yes puts the next value in the setting and starts
 * Kodi again, never under something that plays, and only once that is noted down. Default, the
 * last stage, asks nothing, and leaves out every display that was not kept in this sequence where
 * another one can be used. Two starts at most are made by this, and then nothing is left noted
 * down.
 *
 * Only a change made this way is followed: a setting that names another value by the start (it
 * was changed by other means: JSON-RPC, guisettings.xml) forgets what was noted down.
 *
 * Only what is decided is here, with nothing of Kodi in it, so that it can be tested by itself.
 */

inline constexpr const char* DEFAULT = "Default";

//! The value of the setting that a start uses
enum class Stage
{
  CHOSEN, //!< the monitor chosen, which this start asks about
  PREVIOUS, //!< it was not kept: the one of before, which this start asks about
  DEFAULT, //!< neither was kept: Default, without what was not kept, and no question
};

//! What is noted down between two starts of Kodi
struct Note
{
  Stage stage{Stage::CHOSEN}; //!< what the next start uses
  std::string previous; //!< the value of the setting before the change (Kodi showed itself there)
  std::string chosen; //!< ... and the one the change gave it
  //! the displays that were not kept in this sequence (as the outputs name them, with their
  //! device), and the values of the setting that a start could not take
  std::vector<std::string> refused;

  bool operator==(const Note&) const = default;
};

//! The value of the setting for a stage
inline std::string ValueOf(const Note& note, Stage stage)
{
  return stage == Stage::CHOSEN ? note.chosen : stage == Stage::PREVIOUS ? note.previous : DEFAULT;
}

//! The stage after a stage that was not kept: the one of before is skipped where it is Default
inline Stage After(const Note& note, Stage stage)
{
  if (stage == Stage::CHOSEN && note.previous != DEFAULT)
    return Stage::PREVIOUS;
  return Stage::DEFAULT;
}

//! What is noted down for a change from previous (the value Kodi shows itself with) to chosen
inline Note Arm(const std::string& previous, const std::string& chosen)
{
  return {Stage::CHOSEN, previous, chosen, {}};
}

//! How a change of the setting ends (CWinSystemGbm::ChangeScreen())
enum class Change
{
  STAYS, //!< on the output in use: the next start takes it too
  MOVED, //!< Kodi moved to it while it runs, and the user kept it
  REFUSED, //!< the setting keeps the value it had
  RESTART_NOW, //!< the user said to start Kodi again now
  NOT_NOW, //!< ... said not now: the next start takes it
  DEFERRED, //!< it could not be moved to now (changed from elsewhere, the display asleep)
  LOST, //!< the move and the way back failed: Kodi is started again
};

/*!
 * \brief Whether a change is noted down: every one after which the next start would use a display
 *        that nobody saw this Kodi show itself on
 */
inline bool ArmsFor(Change change)
{
  return change == Change::RESTART_NOW || change == Change::NOT_NOW || change == Change::DEFERRED ||
         change == Change::LOST;
}

//! What a change does with what is noted down
enum class NoteDown
{
  NOTHING, //!< left as it is (a move made while Kodi runs may still be undone, and need it)
  FORGET, //!< removed: the next start uses the value that Kodi shows itself with
  ARM, //!< Arm(working, chosen) is written; where it cannot be, the setting keeps what it had
};

/*!
 * \param working the value of the setting that Kodi shows itself with
 * \param chosen the one the change gives it
 */
inline NoteDown NoteFor(Change change, const std::string& working, const std::string& chosen)
{
  if (!ArmsFor(change))
    return change == Change::STAYS ? NoteDown::FORGET : NoteDown::NOTHING;
  return chosen == working ? NoteDown::FORGET : NoteDown::ARM;
}

namespace DETAIL
{
inline const char* StageName(Stage stage)
{
  return stage == Stage::CHOSEN ? "chosen" : stage == Stage::PREVIOUS ? "previous" : "default";
}

//! A value added to the refused, once
inline void Add(std::vector<std::string>& refused, const std::string& value)
{
  if (!value.empty() && std::ranges::find(refused, value) == refused.end())
    refused.emplace_back(value);
}
} // namespace DETAIL

//! As it is written down: one line each, the values last on their lines (they may hold spaces)
inline std::string Serialize(const Note& note)
{
  std::string text = "hades-monitor-confirm 2\n";
  text += std::string("stage ") + DETAIL::StageName(note.stage) + "\n";
  text += "previous " + note.previous + "\n";
  text += "chosen " + note.chosen + "\n";
  for (const std::string& refused : note.refused)
    text += "refused " + refused + "\n";
  return text;
}

//! What was written down; nothing for anything else (an empty file, another format, a broken one)
inline std::optional<Note> Parse(const std::string& text)
{
  std::istringstream in(text);
  std::string line;
  const auto field = [&in, &line](const char* name, std::string& value)
  {
    const std::string key = std::string(name) + " ";
    if (!std::getline(in, line) || line.compare(0, key.size(), key) != 0)
      return false;
    value = line.substr(key.size());
    return true;
  };

  Note note;
  std::string version, stage;
  if (!std::getline(in, version) || version != "hades-monitor-confirm 2" ||
      !field("stage", stage) || !field("previous", note.previous) || !field("chosen", note.chosen))
    return std::nullopt;
  if (stage == "chosen")
    note.stage = Stage::CHOSEN;
  else if (stage == "previous")
    note.stage = Stage::PREVIOUS;
  else if (stage == "default")
    note.stage = Stage::DEFAULT;
  else
    return std::nullopt;
  while (std::getline(in, line))
  {
    const std::string key = "refused ";
    if (line.compare(0, key.size(), key) != 0 || line.size() == key.size() ||
        note.refused.size() >= 8)
      return std::nullopt;
    note.refused.emplace_back(line.substr(key.size()));
  }
  if (note.previous.empty() || note.chosen.empty() || note.previous == note.chosen ||
      (note.stage == Stage::PREVIOUS && note.previous == DEFAULT))
    return std::nullopt;
  return note;
}

//! What a start does, decided before it chooses its output
struct Begin
{
  bool active{false}; //!< a sequence goes on: this start uses use, without exclude
  bool drop{false}; //!< what was noted down is forgotten (unreadable, or another value since)
  Stage stage{Stage::CHOSEN}; //!< the stage of this start
  std::string use; //!< the value of the setting that this start's choice of its output uses
  //! what that choice leaves out where another output can be used
  std::vector<std::string> exclude;
  //! written before the output is chosen: what the next start uses where this one keeps nothing
  std::optional<Note> next;
  Note note; //!< what was noted down for this start
  //! that could not be written: this start uses the value of the stage after (Unwritten())
  bool unwritten{false};
};

/*!
 * \brief What a start does with what was noted down, before it chooses its output
 * \param note what was noted down; \param present whether anything was (a note that cannot be
 *        read is forgotten)
 * \param setting the value of the setting
 */
inline Begin AtBegin(const std::optional<Note>& note, bool present, const std::string& setting)
{
  Begin begin;
  if (!note)
  {
    begin.drop = present;
    return begin;
  }

  // The values that this sequence leaves in the setting by each stage: anything else was set by
  // other means since, and the sequence is not that change any more
  const Note& n = *note;
  const bool ours = setting == n.chosen ||
                    (n.stage != Stage::CHOSEN && setting == n.previous) ||
                    (n.stage == Stage::DEFAULT && setting == DEFAULT);
  if (!ours)
  {
    begin.drop = true;
    return begin;
  }

  begin.active = true;
  begin.note = n;
  begin.stage = n.stage;
  begin.use = ValueOf(n, n.stage);
  begin.exclude = n.refused;
  // (what the next start uses where this one keeps nothing: the stage after, without the value of
  // this one, which a start that ends before its question does not tell of)
  begin.next = n;
  begin.next->stage = After(n, n.stage);
  if (begin.stage != Stage::DEFAULT)
    DETAIL::Add(begin.next->refused, begin.use);
  return begin;
}

/*!
 * \brief A start that could not note down what the next start uses (the disk refuses it): it does
 *        not use the value of its stage, which a start that ends before its question would then
 *        take at every start, but that of the stage after, as if this one had not been kept, and
 *        it leaves out what that one left out and the value it does not use. Default, the last
 *        stage, is used as it is (it asks nothing and ends the sequence).
 *
 * What this start then decides makes no start of Kodi where it cannot be noted down either
 * (CDRMDisplayWatch::ConfirmMonitor()): while the disk refuses, every start is one of these, and
 * none takes the value that was not kept.
 */
inline Begin Unwritten(const Begin& begin)
{
  if (!begin.active || !begin.next || begin.stage == Stage::DEFAULT)
    return begin;
  Begin moved = begin;
  moved.unwritten = true;
  moved.stage = begin.next->stage;
  moved.use = ValueOf(begin.note, moved.stage);
  DETAIL::Add(moved.exclude, begin.use);
  moved.note.stage = moved.stage;
  moved.note.refused = moved.exclude;
  moved.next = moved.note;
  moved.next->stage = After(moved.note, moved.stage);
  if (moved.stage != Stage::DEFAULT)
    DETAIL::Add(moved.next->refused, moved.use);
  return moved;
}

//! What a start does once its interface is up
enum class Act
{
  NOTHING, //!< no sequence goes on
  ASK, //!< the question, about the display that Kodi shows itself on
  FINAL, //!< the setting is Default from now on, nothing is noted down any more, the user is told
  RESTART, //!< the setting gets the next value, and Kodi is started again (once nothing plays)
};

struct Gui
{
  Act act{Act::NOTHING};
  Stage stage{Stage::CHOSEN}; //!< what the question is about (ASK)
  std::string setting; //!< the value the setting is given now; empty: it is not changed
  //! what is written now; nothing with remove: removed; nothing without it: left as it is
  std::optional<Note> write;
  bool remove{false};
  //! the start could not take the output it was to use (Kodi is on another one): the user is told
  bool notTaken{false};
};

/*!
 * \brief What a start does once its interface is up
 * \param onUse Kodi shows itself on the output that the value of its stage names (with Default:
 *        the one it chose, which it always does)
 * \param onPrevious ... on the one that the value of before names
 */
inline Gui AtGui(const Begin& begin, bool onUse, bool onPrevious)
{
  Gui gui;
  if (!begin.active)
  {
    gui.remove = begin.drop;
    return gui;
  }

  if (begin.stage == Stage::DEFAULT)
  {
    gui.act = Act::FINAL;
    gui.setting = DEFAULT;
    gui.remove = true;
    return gui;
  }

  if (onUse)
  {
    gui.act = Act::ASK;
    gui.stage = begin.stage;
    return gui;
  }

  // The start could not take that output: the value is not kept, and what it is is told
  gui.notTaken = true;
  Note next = *begin.next;
  DETAIL::Add(next.refused, begin.use);
  if (next.stage == Stage::PREVIOUS && onPrevious)
  {
    // ... Kodi is on the one of before already: it is asked about here, and not after a start
    next.stage = Stage::DEFAULT;
    gui.act = Act::ASK;
    gui.stage = Stage::PREVIOUS;
    gui.setting = next.previous;
    gui.write = next;
    return gui;
  }
  if (next.stage == Stage::DEFAULT)
  {
    // ... Kodi is on the display that the start chose, without what was not kept: Default
    gui.act = Act::FINAL;
    gui.setting = DEFAULT;
    gui.remove = true;
    return gui;
  }
  gui.act = Act::RESTART;
  gui.setting = ValueOf(next, next.stage);
  gui.write = next;
  return gui;
}

/*!
 * \brief What is done with the answer to the question
 * \param note what is noted down now (written before the question: the next stage)
 * \param stage what the question was about
 * \param kept the user answered yes; anything else (no, back, the time running out, a dialog that
 *        something else closed, a question that could not be shown) is not
 * \param shown the display that the question was asked on, as the outputs name it with its device
 */
inline Gui AfterAnswer(const Note& note, Stage stage, bool kept, const std::string& shown)
{
  Gui gui;
  if (kept)
  {
    gui.act = Act::NOTHING;
    gui.setting = ValueOf(note, stage);
    gui.remove = true;
    return gui;
  }
  Note next = note;
  next.stage = After(note, stage);
  DETAIL::Add(next.refused, shown);
  gui.act = Act::RESTART;
  gui.setting = ValueOf(next, next.stage);
  gui.write = next;
  return gui;
}

/*!
 * \brief Set while Kodi gives the setting the value of a decision: the window system takes it as it
 *        is then (no move, no question, nothing noted down)
 */
inline std::atomic<bool> g_quiet{false};

} // namespace MONITOR_CONFIRM
} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
