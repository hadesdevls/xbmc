/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogHadesMeter.h"

#include "FileItem.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIProgressControl.h"
#include "guilib/WindowIDs.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "network/hadesweb/Phones.h"
#include "utils/Variant.h"
#include "windowing/gbm/measure/Session.h"

#include <algorithm>
#include <memory>

using namespace KODI::WINDOWING::GBM::MEASURE;

namespace
{
// (one for each of the places where the guide draws)
constexpr int LIST_CARD = 50;
constexpr int LIST_SIDE = 51;
constexpr int LIST_BELOW = 52;
constexpr int LIST_NUMBERS = 60;
constexpr int PROGRESS = 70;

//! What a file calls itself is written by whoever made it
std::string LabelOf(const Choice& choice)
{
  return choice.does.what == Press::FILE ? HADESWEB::CleanName(choice.label, 48) : choice.label;
}

const char* LookOf(Sheet::Look look)
{
  switch (look)
  {
    case Sheet::Look::CARD:
      return "card";
    case Sheet::Look::SIDE:
      return "side";
    case Sheet::Look::BELOW:
      return "below";
    case Sheet::Look::NOTHING:
      break;
  }
  return "nothing";
}
} // namespace

CGUIDialogHadesMeter::CGUIDialogHadesMeter()
  : CGUIDialogHadesOverlay(WINDOW_DIALOG_HADES_METER,
                           "DialogHadesMeter.xml",
                           "special://xbmc/system/hades/overlays/DialogHadesMeter.xml")
{
  m_modalityType = DialogModalityType::MODAL;
  m_loadType = LOAD_EVERY_TIME;
}

void CGUIDialogHadesMeter::OnInitWindow()
{
  m_shown = false;
  m_row = -1;
  // (what is shown and what is not depends on it: before the window is there)
  SetProperty("look", CVariant{"nothing"});
  CGUIDialogHadesOverlay::OnInitWindow();
  Show();
}

void CGUIDialogHadesMeter::OnDeinitWindow(int nextWindowID)
{
  for (const int list : {LIST_CARD, LIST_SIDE, LIST_BELOW, LIST_NUMBERS})
  {
    CGUIMessage reset(GUI_MSG_LABEL_RESET, GetID(), list);
    OnMessage(reset);
  }
  m_choices.Clear();
  m_numbers.Clear();
  CGUIDialogHadesOverlay::OnDeinitWindow(nextWindowID);
  CSession::Get().WindowClosed();
}

void CGUIDialogHadesMeter::FrameMove()
{
  // (it is opened by its guide, and by nobody else)
  if (!CSession::Get().IsOpen())
  {
    Close();
    return CGUIDialogHadesOverlay::FrameMove();
  }
  CSession::Get().Frame();
  Show();
  Focus();
  CGUIDialogHadesOverlay::FrameMove();
}

int CGUIDialogHadesMeter::List() const
{
  return m_sheet.look == Sheet::Look::CARD    ? LIST_CARD
         : m_sheet.look == Sheet::Look::SIDE  ? LIST_SIDE
         : m_sheet.look == Sheet::Look::BELOW ? LIST_BELOW
                                              : 0;
}

void CGUIDialogHadesMeter::Show()
{
  Sheet sheet = CSession::InWords(CSession::Get().Now());
  const bool another = !m_shown || sheet.screen != m_sheet.screen;
  const auto put = [this](const char* name, const std::string& before, const std::string& now)
  {
    if (!m_shown || before != now)
      SetProperty(name, CVariant{now});
  };
  put("title", m_sheet.title, sheet.title);
  put("text", m_sheet.text, sheet.text);
  put("note", m_sheet.note, sheet.note);
  put("look", LookOf(m_sheet.look), LookOf(sheet.look));
  if (!m_shown || sheet.part != m_sheet.part)
  {
    SetProperty("part", CVariant{sheet.part < 0 ? std::string{} : std::to_string(sheet.part)});
    if (auto* bar = dynamic_cast<CGUIProgressControl*>(GetControl(PROGRESS)))
      bar->SetPercentage(static_cast<float>(std::max(sheet.part, 0)));
  }
  const int list = List();
  m_sheet = std::move(sheet);
  ShowNumbers(m_sheet);
  ShowChoices(m_sheet, another || !m_shown || list != List());
  m_shown = true;
}

/*!
 * \param another it is another step: the focus goes to the one that this step begins with, and else it stays
 */
void CGUIDialogHadesMeter::ShowChoices(const Sheet& sheet, bool another)
{
  std::vector<std::string> rows;
  for (const Choice& one : sheet.choices)
    rows.push_back(LabelOf(one) + '\n' + one.note + '\n' + one.value + '\n' + (one.can ? 'y' : 'n') + (one.is ? 'y' : 'n'));
  const int list = List();
  if (!list || (!another && rows == m_rows))
  {
    m_rows = std::move(rows);
    return;
  }
  CGUIMessage now(GUI_MSG_ITEM_SELECTED, GetID(), list);
  OnMessage(now);
  // (one more row, or one that says something else: whoever is there stays where they were)
  const int row = another || rows.size() != m_rows.size() ? static_cast<int>(sheet.first) : now.GetParam1();
  m_rows = std::move(rows);

  m_choices.Clear();
  for (const Choice& one : sheet.choices)
  {
    const auto item = std::make_shared<CFileItem>(LabelOf(one));
    item->SetLabel2(one.note);
    item->SetProperty("can", CVariant{one.can});
    item->SetProperty("is", CVariant{one.is});
    item->SetProperty("value", CVariant{one.value});
    m_choices.Add(item);
  }
  CGUIMessage bind(GUI_MSG_LABEL_BIND, GetID(), list, row, 0, &m_choices);
  OnMessage(bind);
  m_row = row;
}

//! The list of a step takes the focus once it is seen, which may be some frames later
void CGUIDialogHadesMeter::Focus()
{
  const int list = List();
  if (!list || (m_row < 0 && GetFocusedControlID() == list))
    return;
  if (const CGUIControl* control = GetControl(list); !control || !control->IsVisible() || !control->CanFocus())
    return;
  CGUIMessage focus(GUI_MSG_SETFOCUS, GetID(), list, std::max(m_row, 0) + 1);
  OnMessage(focus);
  m_row = -1;
}

void CGUIDialogHadesMeter::ShowNumbers(const Sheet& sheet)
{
  if (static_cast<size_t>(m_numbers.Size()) == sheet.numbers.size() &&
      std::ranges::equal(sheet.numbers, std::vector<std::shared_ptr<CFileItem>>(m_numbers.begin(), m_numbers.end()), {},
                         [](const Reached& one) { return one.name + '\n' + one.before + '\n' + one.after; },
                         [](const std::shared_ptr<CFileItem>& item)
                         { return item->GetLabel() + '\n' + item->GetProperty("before").asString() + '\n' + item->GetProperty("after").asString(); }))
    return;
  m_numbers.Clear();
  for (const Reached& one : sheet.numbers)
  {
    const auto item = std::make_shared<CFileItem>(one.name);
    item->SetProperty("before", CVariant{one.before});
    item->SetProperty("after", CVariant{one.after});
    m_numbers.Add(item);
  }
  SetProperty("numbers", CVariant{sheet.numbers.empty() ? "" : "yes"});
  CGUIMessage bind(GUI_MSG_LABEL_BIND, GetID(), LIST_NUMBERS, 0, 0, &m_numbers);
  OnMessage(bind);
}

void CGUIDialogHadesMeter::Choose(int row)
{
  if (row < 0 || row >= static_cast<int>(m_sheet.choices.size()) || !m_sheet.choices[static_cast<size_t>(row)].can)
    return;
  // (of the step that was seen: if it is another by now, nothing is done)
  CSession::Get().Do(m_sheet.choices[static_cast<size_t>(row)].does, m_sheet.screen);
}

bool CGUIDialogHadesMeter::OnMessage(CGUIMessage& message)
{
  if (message.GetMessage() == GUI_MSG_CLICKED && List() && message.GetSenderId() == List())
  {
    // (the mouse and the remote control; not its other menu)
    if (message.GetParam1() == ACTION_SELECT_ITEM || message.GetParam1() == ACTION_MOUSE_LEFT_CLICK)
    {
      CGUIMessage now(GUI_MSG_ITEM_SELECTED, GetID(), List());
      OnMessage(now);
      Choose(now.GetParam1());
    }
    return true;
  }
  return CGUIDialogHadesOverlay::OnMessage(message);
}

bool CGUIDialogHadesMeter::OnAction(const CAction& action)
{
  const bool leaves = action.GetID() == ACTION_PREVIOUS_MENU || action.GetID() == ACTION_NAV_BACK;
  if (m_sheet.look == Sheet::Look::NOTHING)
  {
    // (nothing says which button does what: any of them makes a pause. The volume and the like go on being what they are)
    if (!m_sheet.choices.empty() &&
        (leaves || (action.GetID() >= ACTION_MOVE_LEFT && action.GetID() <= ACTION_SELECT_ITEM) || action.GetID() == ACTION_STOP ||
         action.GetID() == ACTION_PAUSE || action.GetID() == ACTION_PLAYER_PLAY || action.GetID() == ACTION_PLAYER_PLAYPAUSE ||
         action.GetID() == ACTION_SHOW_INFO || action.GetID() == ACTION_CONTEXT_MENU || action.GetID() == ACTION_MOUSE_LEFT_CLICK))
    {
      CSession::Get().Do({Press::BACK, 0, {}}, m_sheet.screen);
      return true;
    }
    return CGUIDialogHadesOverlay::OnAction(action);
  }
  if (leaves)
  {
    // (where the guide has a way back it is that one; where it is busy, it is over in a moment)
    CSession::Get().Do({Press::BACK, 0, {}}, m_sheet.screen);
    return true;
  }
  return CGUIDialogHadesOverlay::OnAction(action);
}
