/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Utils/AEPcmControl.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace AE::SOUND::EDITOR
{
enum class Action
{
  LOAD,
  VIEW,
  ENABLE,
  DISABLE,
  UNDO,
  REMOVE,
  SEPARATE, // This output gets its own.
  GENERAL // It goes back to the general one.
};

// Where a list opens again: on the row that was chosen, which can have more rows before it
// by now, or fewer. If that one has gone, on the first, which changes nothing by itself.
template<class Rows, class Is>
[[nodiscard]] int RowWhere(const Rows& rows, Is is)
{
  const auto row = std::find_if(rows.begin(), rows.end(), is);
  return row == rows.end() ? 0 : static_cast<int>(row - rows.begin());
}
// Turn on and turn off are one row, to compare with one button.
[[nodiscard]] inline int RowOf(const std::vector<Action>& rows, std::optional<Action> last)
{
  const auto turns = [](Action action)
  { return action == Action::ENABLE || action == Action::DISABLE; };
  return RowWhere(rows, [&](Action row)
                  { return last && (row == *last || (turns(row) && turns(*last))); });
}

// From a menu to a change of what comes from a file: the equalizer and the room
// correction. Every dialog can stay open while the user signs out, Kodi closes or
// the sound goes to another output. Ask for the engine again after each one, let it
// refuse a change that belongs to an earlier session, and change what the menu
// showed. False: the user leaves the menu, or it is of nobody any more.
//
// Dialog::GENERAL: one choice is for every output that has none of its own. If not,
// each output has its own, and nothing is for all.
template<class Dialog>
bool Visit(Dialog& dialog)
{
  using Kind = typename Dialog::Kind;
  using Content = typename Kind::Content;
  auto* control = dialog.Engine();
  if (!control)
    return false;
  const auto state = control->Get();
  std::vector<Action> actions{Action::LOAD};
  if (state.choice.filters)
  {
    actions.push_back(Action::VIEW);
    actions.push_back(state.choice.on ? Action::DISABLE : Action::ENABLE);
  }
  if (state.previous)
    actions.push_back(Action::UNDO);
  if constexpr (!Dialog::GENERAL)
  {
    if (state.choice.filters)
      actions.push_back(Action::REMOVE);
  }
  else if (state.own)
    actions.push_back(Action::GENERAL);
  else if (!state.place.key.empty())
    actions.push_back(Action::SEPARATE);
  const auto action = dialog.Choose(actions, state);
  if (!action || std::find(actions.begin(), actions.end(), *action) == actions.end())
    return false;

  SOUND::Choice<Content> next{state.choice.filters, *action == Action::ENABLE};
  if (*action == Action::VIEW)
  {
    dialog.Review(*next.filters, state, false);
    return true;
  }
  // An output starts with a copy of the general one, and sounds the same. If there
  // is nothing to copy, with a file.
  if (*action == Action::SEPARATE && state.choice.filters)
    next = state.choice;
  else if (*action == Action::GENERAL)
  {
    if constexpr (Dialog::GENERAL)
      if (!dialog.Give(state))
        return true;
    next = {};
  }
  else if (*action == Action::REMOVE)
    next = {};
  else if (*action == Action::LOAD || *action == Action::SEPARATE)
  {
    const auto path = dialog.Pick(*action, state);
    if (path.empty())
      return true;
    auto result = dialog.Load(path, state);
    if (!result)
      return true;
    auto* filters = std::get_if<Content>(&*result);
    if (!filters)
    {
      dialog.Report(*result);
      return true;
    }
    if (!dialog.Changes(*filters))
    {
      dialog.Neutral();
      return true;
    }
    if (!dialog.Review(*filters, state, true))
      return true;
    next = {std::make_shared<const Content>(std::move(*filters)), true};
  }

  control = dialog.Engine();
  if (!control)
    return false;
  const auto whose =
      !Dialog::GENERAL || *action == Action::SEPARATE ? state.place.key : state.Whose();
  const auto change = *action == Action::UNDO ? control->Undo(state.session, state.place.key)
                                              : control->Set(state.session, whose, std::move(next));
  if (!change)
    return false;
  if (!dialog.Save(*change))
    dialog.NotSaved();
  return true;
}

template<class Dialog>
void Edit(Dialog& dialog)
{
  while (Visit(dialog))
  {
  }
}
} // namespace AE::SOUND::EDITOR
