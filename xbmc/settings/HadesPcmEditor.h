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
  UNDO
};

// One visit to the equalizer, from the menu to the change. Every dialog can stay
// open while the user signs out or Kodi closes. Ask for the engine again after
// each one, and let it refuse a change that belongs to an earlier session.
template<class Dialog>
void Edit(Dialog& dialog)
{
  auto* control = dialog.Engine();
  if (!control)
    return;
  const auto state = control->Get();
  if (state.unusable)
    dialog.Unusable();

  std::vector<Action> actions{Action::IMPORT};
  if (state.choice.filters)
  {
    actions.push_back(Action::VIEW);
    actions.push_back(state.choice.on ? Action::DISABLE : Action::ENABLE);
  }
  if (state.previous)
    actions.push_back(Action::UNDO);
  const auto action = dialog.Choose(actions, state);
  if (!action || std::find(actions.begin(), actions.end(), *action) == actions.end())
    return;

  Choice next{state.choice.filters, *action == Action::ENABLE};
  if (*action == Action::VIEW)
  {
    dialog.Review(*next.filters, state, false);
    return;
  }
  if (*action == Action::IMPORT)
  {
    const auto path = dialog.Pick();
    if (path.empty())
      return;
    auto result = dialog.Load(path);
    if (!result)
      return;
    auto* filters = std::get_if<Filters>(&*result);
    if (!filters)
      return dialog.Report(*result);
    if (!ChangesSound(filters->profile))
      return dialog.Neutral();
    if (!dialog.Review(*filters, state, true))
      return;
    next = {std::make_shared<const Filters>(std::move(*filters)), true};
  }

  control = dialog.Engine();
  if (!control || !(*action == Action::UNDO ? control->Undo(state.session)
                                            : control->Set(state.session, std::move(next))))
    return;
  const auto now = control->Get();
  if (!dialog.Save(now.choice))
    dialog.NotSaved();
  if (now.unusable)
    dialog.Unusable();
}
} // namespace AE::PEQ::EDITOR
