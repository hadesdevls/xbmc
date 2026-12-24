/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Utils/AEPeqImport.h"

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

namespace AE::PEQ::EDITOR
{
// Individual peaking filters. The designer also checks the complete cascade
// for every output, including the part after the end of its test impulse.
constexpr Limits BOUNDS{16, 10, 0.1, 20, 18, -60, 0};

enum class Action
{
  IMPORT,
  INSPECT,
  DISABLE,
  UNDO
};

// Only the ticket goes to the worker. Recheck the account and output after
// every dialog, including a confirmation left open during a device change.
// The owner and dialog are never captured by detached work.
template<class Dialog>
void Edit(Dialog& dialog, const Output& output)
{
  auto* owner = dialog.Current(output);
  if (!owner)
    return;
  auto current = owner->Selected(output.account);
  std::vector<Action> actions{Action::IMPORT};
  if (current)
  {
    actions.push_back(Action::INSPECT);
    actions.push_back(Action::DISABLE);
  }
  if (owner->CanUndo(output.account))
    actions.push_back(Action::UNDO);

  const auto choice = dialog.Choose(actions, output, !!current);
  if (!choice || std::find(actions.begin(), actions.end(), *choice) == actions.end())
    return;
  if (dialog.Current(output) != owner)
    return dialog.Changed();

  switch (*choice)
  {
    case Action::INSPECT:
      dialog.Review(output, *current, false);
      return;
    case Action::DISABLE:
      if (!owner->Disable(output.account))
        dialog.Changed();
      return;
    case Action::UNDO:
      if (!owner->Undo(output.account))
        dialog.Changed();
      return;
    case Action::IMPORT:
      break;
  }

  const auto path = dialog.Pick();
  if (path.empty())
    return;
  if (dialog.Current(output) != owner)
    return dialog.Changed();
  auto ticket = owner->Begin(output.account, BOUNDS);
  if (!ticket)
    return dialog.Changed();

  const auto result = dialog.Load(ticket, path);
  bool changed = dialog.Current(output) != owner;
  if (!changed && result)
  {
    if (const auto* candidate = std::get_if<Import::Candidate>(&*result))
    {
      if (dialog.Review(output, candidate->Contents(), true))
      {
        changed = dialog.Current(output) != owner;
        if (!changed && owner->Confirm(output.account, ticket, *candidate))
          return;
        changed = true;
      }
    }
    else
      dialog.Report(*result);
  }
  // A modal dialog can outlive the engine. Release the ticket only through
  // the live owner. Cancel cannot revoke a later import.
  if (dialog.SameOwner())
    owner->Cancel(ticket);
  if (changed)
    dialog.Changed();
}
} // namespace AE::PEQ::EDITOR
