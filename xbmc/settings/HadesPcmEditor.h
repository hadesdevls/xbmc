/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Utils/AEPeqControl.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace AE::PEQ::EDITOR
{
enum class Action
{
  IMPORT,
  VIEW,
  ENABLE,
  DISABLE,
  UNDO,
  SEPARATE, // This output gets its own.
  GENERAL // It goes back to the general one.
};

// From the menu to the change. Every dialog can stay open while the user signs
// out, Kodi closes or the sound goes to another output. Ask for the engine again
// after each one, let it refuse a change that belongs to an earlier session, and
// change the filters that the menu showed. True: the menu has something else to
// offer.
template<class Dialog>
bool Visit(Dialog& dialog)
{
  auto* control = dialog.Engine();
  if (!control)
    return false;
  const auto state = control->Get();
  std::vector<Action> actions{Action::IMPORT};
  if (state.choice.filters)
  {
    actions.push_back(Action::VIEW);
    actions.push_back(state.choice.on ? Action::DISABLE : Action::ENABLE);
  }
  if (state.previous)
    actions.push_back(Action::UNDO);
  if (state.own)
    actions.push_back(Action::GENERAL);
  else if (!state.place.key.empty())
    actions.push_back(Action::SEPARATE);
  const auto action = dialog.Choose(actions, state);
  if (!action || std::find(actions.begin(), actions.end(), *action) == actions.end())
    return false;

  Choice next{state.choice.filters, *action == Action::ENABLE};
  if (*action == Action::VIEW)
  {
    dialog.Review(*next.filters, state, false);
    return false;
  }
  // An output starts with a copy of the general one, and sounds the same. If there
  // is nothing to copy, with a file.
  const bool copy = *action == Action::SEPARATE && state.choice.filters;
  if (copy)
    next = state.choice;
  else if (*action == Action::GENERAL)
  {
    if (!dialog.Give(state))
      return false;
    next = {};
  }
  else if (*action == Action::IMPORT || *action == Action::SEPARATE)
  {
    const auto path = dialog.Pick();
    if (path.empty())
      return false;
    auto result = dialog.Load(path);
    if (!result)
      return false;
    auto* filters = std::get_if<Filters>(&*result);
    if (!filters)
    {
      dialog.Report(*result);
      return false;
    }
    if (!ChangesSound(filters->profile))
    {
      dialog.Neutral();
      return false;
    }
    if (!dialog.Review(*filters, state, true))
      return false;
    next = {std::make_shared<const Filters>(std::move(*filters)), true};
  }

  control = dialog.Engine();
  if (!control)
    return false;
  const auto whose = *action == Action::SEPARATE ? state.place.key : state.Whose();
  const auto change = *action == Action::UNDO
                          ? control->Undo(state.session, state.place.key)
                          : control->Set(state.session, whose, std::move(next));
  if (!change)
    return false;
  if (!dialog.Save(*change))
    dialog.NotSaved();
  return copy;
}

template<class Dialog>
void Edit(Dialog& dialog)
{
  while (Visit(dialog))
  {
  }
}
} // namespace AE::PEQ::EDITOR
