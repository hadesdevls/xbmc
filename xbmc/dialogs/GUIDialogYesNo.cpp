/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogYesNo.h"

#include "ServiceBroker.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "input/actions/ActionIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/helpers/DialogHelper.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/HadesProfileKey.h"
#include "settings/HadesProfileOwner.h"

struct CGUIDialogYesNo::PictureQuestion
{
  struct PictureLabels
  {
    std::string heading;
    std::string movie; //!< Localized format string with one profile number
    std::string input;
    std::string restore;
    std::string keep;
    std::string end;
  };

  std::weak_ptr<const KODI::SETTINGS::PROFILES::PREVIEW::CProfileOwner::Offer> offer;
  KODI::SETTINGS::PROFILES::PREVIEW::CProfileKey key;
  PictureLabels labels;
  uint64_t started{};
  uint64_t interruptions{};
  bool refocus{};
  bool drawn{};
  bool accepted{};
};

std::optional<KODI::SETTINGS::PROFILES::PREVIEW::Confirmed> CGUIDialogYesNo::ShowPictureProfile(
    KODI::SETTINGS::PROFILES::PREVIEW::CProfileOwner& owner,
    uint64_t action)
{
  using namespace KODI::SETTINGS::PROFILES::PREVIEW;
  const auto app = CServiceBroker::GetAppMessenger();
  if (!app || !app->IsProcessThread() || !action)
    return {};
  const auto now = CProfileKey::Time() / 1000;
  if (!owner.Valid(now) || !owner.m_state->offer || owner.m_state->offer->action != action)
    return {};

  auto* gui = CServiceBroker::GetGUI();
  auto* dialog = gui ? gui->GetWindowManager().GetWindow<CGUIDialogYesNo>(
                           WINDOW_DIALOG_HADES_PROFILE_CONFIRM)
                     : nullptr;
  if (dialog && dialog->m_picture)
    return {}; // Never replace an existing question from inside its modal loop.
  // All six labels come from this TV, including the profile number format.
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const PictureQuestion::PictureLabels labels{strings.Get(65850), strings.Get(65851),
                                              strings.Get(65852), strings.Get(65853),
                                              strings.Get(65854), strings.Get(65855)};
  const auto slot = labels.movie.find("{0:d}");
  const auto view = owner.Read(owner.m_state->viewer.lock(), now);
  if (!dialog || dialog->IsDialogRunning() ||
      gui->GetWindowManager().IsWindowActive(WINDOW_DIALOG_YES_NO, false) ||
      !view || !view->pending || view->action != action ||
      labels.heading.empty() || labels.input.empty() || slot == std::string::npos ||
      labels.movie.find_first_of("{}") != slot ||
      labels.movie.find_first_of("{}", slot + 5) != std::string::npos ||
      labels.restore.empty() || labels.keep.empty() || labels.end.empty() ||
      labels.keep == labels.restore || labels.keep == labels.end || labels.end == labels.restore)
  {
    owner.CancelOnTV();
    return {};
  }

  // Never keep the TV, reader, proposal or viewer alive through the modal loop.
  auto question = std::make_unique<PictureQuestion>();
  question->offer = owner.m_state->offer;
  question->started = now;
  question->interruptions = owner.m_state->offer->interruptions;
  question->labels = labels;
  question->labels.movie.replace(slot, 5, std::to_string(view->alternate));
  question->labels.movie += "\n" + labels.input;
  std::string heading, text;
  const auto before = dialog->GetClosed(heading, text);
  dialog->Reset();
  dialog->SetHeading(labels.heading);
  dialog->SetText(question->labels.movie);
  dialog->SetChoice(0, labels.restore);
  dialog->SetChoice(1, labels.keep);
  dialog->SetChoice(2, labels.end);
  dialog->SetAutoClose(60000);
  dialog->m_picture = std::move(question);
  dialog->Open();
  if (dialog->IsDialogRunning())
  {
    // The application stopped pumping the modal loop before the close finished.
    dialog->CoverPicture(true);
    dialog->Close(true);
  }
  question = std::move(dialog->m_picture);
  question->key.Disarm();
  if (question->offer.expired())
    return {}; // Replaced, disconnected, revoked, or the TV itself went away.

  const auto ended = CProfileKey::Time() / 1000;
  const auto& asked = question->labels;
  if (owner.m_state->offer->interruptions == question->interruptions && ended >= now &&
      ended - now < 60000 && !dialog->IsAutoClosed() && !dialog->m_bCanceled &&
      !dialog->m_bCustom && dialog->GetClosed(heading, text) == before + 1 &&
      heading == asked.heading && text == asked.movie)
  {
    if (question->accepted && !dialog->IsDeclined())
    {
      if (auto accepted = owner.ConfirmOnTV(action, ended))
        return accepted;
    }
    else if (dialog->IsDeclined() &&
             owner.Change(owner.m_state->viewer.lock(), CProfileOwner::Action::RESTORE, action, ended))
      return {};
  }
  owner.CancelOnTV();
  return {};
}

void CGUIDialogYesNo::Open_Internal(bool bProcessRenderLoop,
                                    const std::string& param,
                                    const std::atomic<bool>* abandoned)
{
  // Only ShowPictureProfile can open this instance, once per question.
  if (GetID() == WINDOW_DIALOG_HADES_PROFILE_CONFIRM && (!m_picture || IsDialogRunning()))
    return;
  CGUIDialogBoxBase::Open_Internal(bProcessRenderLoop, param, abandoned);
}

void CGUIDialogYesNo::CoverPicture(bool retiring)
{
  if (!m_picture)
    return;
  m_picture->key.Disarm();
  m_picture->drawn = false;
  m_picture->refocus = true;
  if (retiring || m_closing)
    m_bCanceled = true;
}

bool CGUIDialogYesNo::PictureFocused()
{
  auto* gui = CServiceBroker::GetGUI();
  const auto* control = GetControl(CONTROL_YES_BUTTON);
  return gui && !m_picture->refocus && IsDialogRunning() && !m_closing &&
         !IsAnimating(ANIM_TYPE_WINDOW_OPEN) &&
         gui->GetWindowManager().GetTopmostModalDialog() == GetID() &&
         GetFocusedControlID() == CONTROL_YES_BUTTON && control && control->IsVisible() &&
         !control->IsDisabled() && control->HasFocus();
}

void CGUIDialogYesNo::Render()
{
  CGUIDialogBoxBase::Render();
  if (m_picture && !m_picture->drawn && PictureFocused())
  {
    m_picture->drawn = true;
    m_picture->key.Arm();
  }
}

void CGUIDialogYesNo::Process(unsigned int currentTime, CDirtyRegionList& dirtyregions)
{
  CGUIDialogBoxBase::Process(currentTime, dirtyregions);
  if (!m_picture || !IsDialogRunning() || m_closing)
    return;
  auto& q = *m_picture;
  const auto now = KODI::SETTINGS::PROFILES::PREVIEW::CProfileKey::Time() / 1000;
  bool labels;
  {
    std::unique_lock lock(m_section);
    labels = m_strHeading == q.labels.heading && m_text == q.labels.movie &&
             m_strChoices[0] == q.labels.restore && m_strChoices[1] == q.labels.keep &&
             m_strChoices[2] == q.labels.end;
  }
  const auto offer = q.offer.lock();
  if (!labels || !offer || offer->interruptions != q.interruptions || !offer->stamp ||
      now < offer->stamp || now - offer->stamp >= 1500 ||
      now < q.started || now - q.started >= 60000)
  {
    q.key.Disarm();
    m_bCanceled = true;
    Close();
    return;
  }
  if (q.refocus)
  {
    auto* gui = CServiceBroker::GetGUI();
    if (gui && gui->GetWindowManager().GetTopmostModalDialog() == GetID())
    {
      q.refocus = false;
      SET_CONTROL_FOCUS(CONTROL_NO_BUTTON, 0);
      SetInvalid();
    }
    return;
  }
  if (!PictureFocused())
  {
    q.drawn = false;
    q.key.Disarm();
  }
  else if (q.drawn)
  {
    if (q.key.Take())
    {
      q.accepted = true;
      Close();
    }
    else
      q.key.Arm();
  }
}

CGUIDialogYesNo::CGUIDialogYesNo(int overrideId /* = -1 */)
    : CGUIDialogBoxBase(overrideId == -1 ? WINDOW_DIALOG_YES_NO : overrideId, "DialogConfirm.xml")
{
  Reset();
}

CGUIDialogYesNo::~CGUIDialogYesNo() = default;

bool CGUIDialogYesNo::OnMessage(CGUIMessage& message)
{
  if (m_picture && (m_picture->refocus || m_closing) && message.GetMessage() == GUI_MSG_CLICKED)
    return true;
  if (m_picture && message.GetMessage() == GUI_MSG_LOSTFOCUS)
  {
    m_picture->drawn = false;
    m_picture->key.Disarm();
  }
  switch ( message.GetMessage() )
  {
  case GUI_MSG_CLICKED:
    {
      int iControl = message.GetSenderId();
      int iAction = message.GetParam1();
      if (true || ACTION_SELECT_ITEM == iAction)
      {
        if (iControl == CONTROL_NO_BUTTON)
        {
          m_bConfirmed = false;
          m_bDeclined = true;
          Close();
          return true;
        }
        if (iControl == CONTROL_YES_BUTTON)
        {
          // Ordinary clicks, including mapped input, are never evidence of presence.
          if (m_picture)
            return true;
          m_bConfirmed = true;
          Close();
          return true;
        }
        if (iControl == CONTROL_CUSTOM_BUTTON)
        {
          m_bConfirmed = false;
          m_bCustom = true;
          Close();
          return true;
        }
      }
    }
    break;
  }
  return CGUIDialogBoxBase::OnMessage(message);
}

bool CGUIDialogYesNo::OnBack(int actionID)
{
  m_bCanceled = true;
  m_bConfirmed = false;
  m_bCustom = false;
  return CGUIDialogBoxBase::OnBack(actionID);
}

void CGUIDialogYesNo::OnInitWindow()
{
  m_bDeclined = false;
  if (!m_strChoices[2].empty())
    SET_CONTROL_VISIBLE(CONTROL_CUSTOM_BUTTON);
  else
    SET_CONTROL_HIDDEN(CONTROL_CUSTOM_BUTTON);
  SET_CONTROL_HIDDEN(CONTROL_PROGRESS_BAR);
  SET_CONTROL_FOCUS(m_defaultButtonId, 0);

  CGUIDialogBoxBase::OnInitWindow();
}

bool CGUIDialogYesNo::ShowAndGetInput(const CVariant& heading,
                                      const CVariant& line0,
                                      const CVariant& line1,
                                      const CVariant& line2,
                                      bool& bCanceled)
{
  return ShowAndGetInput(heading, line0, line1, line2, bCanceled, "", "", NO_TIMEOUT);
}

bool CGUIDialogYesNo::ShowAndGetInput(const CVariant& heading,
                                      const CVariant& line0,
                                      const CVariant& line1,
                                      const CVariant& line2,
                                      const CVariant& noLabel /* = "" */,
                                      const CVariant& yesLabel /* = "" */)
{
  bool bDummy(false);
  return ShowAndGetInput(heading, line0, line1, line2, bDummy, noLabel, yesLabel, NO_TIMEOUT);
}

bool CGUIDialogYesNo::ShowAndGetInput(const CVariant& heading,
                                      const CVariant& line0,
                                      const CVariant& line1,
                                      const CVariant& line2,
                                      bool& bCanceled,
                                      const CVariant& noLabel,
                                      const CVariant& yesLabel,
                                      unsigned int autoCloseTime)
{
  CGUIDialogYesNo *dialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO);
  if (!dialog)
    return false;

  dialog->SetHeading(heading);
  dialog->SetLine(0, line0);
  dialog->SetLine(1, line1);
  dialog->SetLine(2, line2);
  if (autoCloseTime)
    dialog->SetAutoClose(autoCloseTime);
  dialog->SetChoice(0, !noLabel.empty() ? noLabel : 106);
  dialog->SetChoice(1, !yesLabel.empty() ? yesLabel : 107);
  dialog->SetChoice(2, "");
  dialog->m_bCanceled = false;
  dialog->m_defaultButtonId = CONTROL_NO_BUTTON;
  dialog->Open();

  bCanceled = dialog->m_bCanceled;
  return (dialog->IsConfirmed()) ? true : false;
}

bool CGUIDialogYesNo::ShowAndGetInput(const CVariant& heading, const CVariant& text)
{
  bool bDummy(false);
  return ShowAndGetInput(heading, text, "", "", bDummy);
}

bool CGUIDialogYesNo::ShowAndGetInput(const CVariant& heading,
                                      const CVariant& text,
                                      bool& bCanceled,
                                      const CVariant& noLabel /* = "" */,
                                      const CVariant& yesLabel /* = "" */,
                                      unsigned int autoCloseTime,
                                      int defaultButtonId /* = CONTROL_NO_BUTTON */)
{
  const DialogResult result =
      ShowAndGetInput(heading, text, noLabel, yesLabel, "", autoCloseTime, defaultButtonId);

  bCanceled = result == DIALOG_RESULT_CANCEL;
  return result == 1;
}

void CGUIDialogYesNo::Reset()
{
  m_bConfirmed = false;
  m_bCanceled = false;
  m_bCustom = false;
  m_bAutoClosed = false;
  m_bDeclined = false;
  m_defaultButtonId = CONTROL_NO_BUTTON;
}

CGUIDialogYesNo::DialogResult CGUIDialogYesNo::GetResult() const
{
  if (m_bCanceled)
    return DIALOG_RESULT_CANCEL;
  else if (m_bCustom)
    return DIALOG_RESULT_CUSTOM;
  else if (IsConfirmed())
    return DIALOG_RESULT_YES;
  else
    return DIALOG_RESULT_NO;
}

CGUIDialogYesNo::DialogResult CGUIDialogYesNo::ShowAndGetInput(
    const CVariant& heading,
    const CVariant& text,
    const CVariant& noLabel,
    const CVariant& yesLabel,
    const CVariant& customLabel,
    unsigned int autoCloseTime,
    int defaultButtonId /* = CONTROL_NO_BUTTON */)
{
  CGUIDialogYesNo *dialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO);
  if (!dialog)
    return DIALOG_RESULT_CANCEL;

  dialog->SetHeading(heading);
  dialog->SetText(text);
  if (autoCloseTime > 0)
    dialog->SetAutoClose(autoCloseTime);
  dialog->m_bCanceled = false;
  dialog->m_bCustom = false;
  dialog->m_defaultButtonId = defaultButtonId;
  dialog->SetChoice(0, !noLabel.empty() ? noLabel : 106);
  dialog->SetChoice(1, !yesLabel.empty() ? yesLabel : 107);
  dialog->SetChoice(2, customLabel);  // Button only visible when label is not empty
  dialog->Open();

  return dialog->GetResult();
}

CGUIDialogYesNo::DialogResult CGUIDialogYesNo::ShowAndGetInput(
    const KODI::MESSAGING::HELPERS::DialogYesNoMessage& options)
{
  //Set default yes/no labels, these might be overwritten further down if specified
  //by the caller
  SetChoice(0, 106);
  SetChoice(1, 107);
  SetChoice(2, "");
  if (!options.heading.isNull())
    SetHeading(options.heading);
  if (!options.text.isNull())
    SetText(options.text);
  if (!options.noLabel.isNull())
    SetChoice(0, options.noLabel);
  if (!options.yesLabel.isNull())
    SetChoice(1, options.yesLabel);
  if (!options.customLabel.isNull())
    SetChoice(2, options.customLabel);
  if (options.autoclose > 0)
    SetAutoClose(options.autoclose);
  m_bCanceled = false;
  m_bCustom = false;
  m_defaultButtonId = CONTROL_NO_BUTTON;

  for (size_t i = 0; i < 3; ++i)
  {
    if (!options.lines[i].isNull())
      SetLine(i, options.lines[i]);
  }

  Open();

  return GetResult();
}

int CGUIDialogYesNo::GetDefaultLabelID(int controlId) const
{
  if (controlId == CONTROL_NO_BUTTON)
    return 106;
  else if (controlId == CONTROL_YES_BUTTON)
    return 107;
  else if (controlId == CONTROL_CUSTOM_BUTTON)
    return -1;
  return CGUIDialogBoxBase::GetDefaultLabelID(controlId);
}
