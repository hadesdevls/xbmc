/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogHadesPhone.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "XBDateTime.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogSelect.h"
#include "dialogs/GUIDialogYesNo.h"
#include "filesystem/File.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIKeyboardFactory.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "network/hadesweb/HadesWeb.h"
#include "network/hadesweb/InputLevel.h"
#include "network/hadesweb/WebKey.h"
#include "pictures/Picture.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/QrCode.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"

#include <algorithm>
#include <optional>
#include <vector>

using namespace HADESWEB;
using Stage = CHadesWeb::Meeting::Stage;

namespace
{
constexpr int BUTTON_CLOSE = 10;
constexpr int BUTTON_AGAIN = 11;
constexpr int BUTTON_NO = 20;
constexpr int BUTTON_LEVEL = 20; //!< and the number of the permission

std::string Text(uint32_t id)
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
}

std::string NameOf(const std::string& name)
{
  return name.empty() ? Text(66321) : name;
}

//! The code as a picture of its own
std::string SaveCode(const std::string& text)
{
  namespace QR = KODI::UTILS::QR;
  const QR::Code code = QR::Encode(text);
  if (code.size == 0)
    return {};
  constexpr int MODULE = 12;
  const int side = (code.size + 2 * QR::QUIET_ZONE) * MODULE;
  std::vector<uint32_t> pixels(static_cast<size_t>(side) * side, 0xFFFFFFFF);
  for (int y = 0; y < code.size * MODULE; ++y)
    for (int x = 0; x < code.size * MODULE; ++x)
      if (code.At(x / MODULE, y / MODULE))
        pixels[static_cast<size_t>(y + QR::QUIET_ZONE * MODULE) * side + x + QR::QUIET_ZONE * MODULE] = 0xFF000000;
  // (a name of its own each time: the textures are kept by theirs)
  const std::string path = StringUtils::Format("special://temp/hades-phone-{}.png", CHadesWeb::Clock());
  if (!CPicture::CreateThumbnailFromSurface(reinterpret_cast<const unsigned char*>(pixels.data()), side, side, side * 4,
                                            path))
    return {};
  return path;
}

void Toast(const std::string& text)
{
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, Text(66300), text);
}
} // namespace

CGUIDialogHadesPhone::CGUIDialogHadesPhone()
  : CGUIDialogHadesOverlay(WINDOW_DIALOG_HADES_PHONE,
                           "DialogHadesPhone.xml",
                           "special://xbmc/system/hades/overlays/DialogHadesPhone.xml")
{
  m_modalityType = DialogModalityType::MODAL;
  m_loadType = LOAD_EVERY_TIME;
}

void CGUIDialogHadesPhone::OnInitWindow()
{
  Begin();
  CGUIDialogHadesOverlay::OnInitWindow();
}

void CGUIDialogHadesPhone::OnDeinitWindow(int nextWindowID)
{
  CHadesWeb::Get().CloseWindow();
  RemoveCode();
  CGUIDialogHadesOverlay::OnDeinitWindow(nextWindowID);
}

void CGUIDialogHadesPhone::Begin()
{
  m_serial = -1;
  m_left = -1;
  RemoveCode();
  m_address = CHadesWeb::Address();
  m_looked = CHadesWeb::Clock();
  SetProperty("stage", CVariant{m_address.empty() ? "nonet" : "wait"});
  if (m_address.empty())
    CHadesWeb::Get().CloseWindow(); // (a code that was there is of an address that is gone)
  else
    CHadesWeb::Get().OpenWindow();
}

/*!
 * \brief The network may come while the window says that there is none, or change while its code is there to be read,
 *        which is then of an address where nobody answers: looked at once a second, and only then
 */
void CGUIDialogHadesPhone::LookAtTheNetwork()
{
  const std::string stage = GetProperty("stage").asString();
  if (stage != "nonet" && stage != "code")
    return;
  const int64_t now = CHadesWeb::Clock();
  if (now - m_looked < 1000)
    return;
  m_looked = now;
  if (CHadesWeb::Address() != m_address)
    Begin();
}

void CGUIDialogHadesPhone::RemoveCode()
{
  if (!m_code.empty())
    XFILE::CFile::Delete(m_code);
  m_code.clear();
  SetProperty("code", CVariant{""});
}

void CGUIDialogHadesPhone::Focus(int control)
{
  CGUIMessage focus(GUI_MSG_SETFOCUS, GetID(), control);
  OnMessage(focus);
}

void CGUIDialogHadesPhone::FrameMove()
{
  // (only while it is open)
  LookAtTheNetwork();
  if (GetProperty("stage").asString() != "nonet")
    Show();
  CGUIDialogHadesOverlay::FrameMove();
}

void CGUIDialogHadesPhone::Show()
{
  const CHadesWeb::Meeting now = CHadesWeb::Get().Now();
  if (now.stage == Stage::CODE || now.stage == Stage::ASKS)
  {
    const int64_t left = std::max<int64_t>(0, (now.until - CHadesWeb::Clock() + 999) / 1000);
    if (left != m_left)
    {
      m_left = left;
      SetProperty("left", CVariant{StringUtils::Format("{}:{:02}", left / 60, left % 60)});
    }
    // (nobody came in time)
    if (left == 0 && now.stage == Stage::CODE)
    {
      SetProperty("stage", CVariant{"gone"});
      Focus(BUTTON_AGAIN);
      RemoveCode();
      return;
    }
  }
  if (now.serial == m_serial)
    return;
  const bool first = m_serial < 0;
  m_serial = now.serial;
  switch (now.stage)
  {
    case Stage::CODE:
      RemoveCode();
      m_code = SaveCode(now.link);
      SetProperty("code", CVariant{m_code});
      SetProperty("address", CVariant{m_address.substr(7)});
      SetProperty("byname", CVariant{CHadesWeb::AddressByName().empty() ? "" : CHadesWeb::AddressByName().substr(7)});
      SetProperty("stage", CVariant{"code"});
      Focus(BUTTON_CLOSE);
      break;
    case Stage::ASKS:
      RemoveCode();
      SetProperty("number", CVariant{StringUtils::Format("{:03} {:03}", now.who.number / 1000, now.who.number % 1000)});
      SetProperty("title", CVariant{StringUtils::Format(Text(66320), NameOf(now.who.name))});
      SetProperty("typed", CVariant{!now.who.scanned});
      SetProperty("stage", CVariant{"ask"});
      Focus(BUTTON_NO);
      break;
    case Stage::IN:
      SetProperty("title", CVariant{StringUtils::Format(Text(66324), NameOf(now.who.name))});
      SetProperty("level", CVariant{CHadesWeb::LevelName(now.level)});
      SetProperty("stage", CVariant{"in"});
      Focus(BUTTON_CLOSE);
      break;
    case Stage::GONE:
      RemoveCode();
      SetProperty("stage", CVariant{"gone"});
      Focus(BUTTON_AGAIN);
      break;
    case Stage::CLOSED:
      // (what was there before the window was opened; else it was closed, or Hades in the browser was turned off)
      if (!first)
        Close();
      break;
  }
}

bool CGUIDialogHadesPhone::OnMessage(CGUIMessage& message)
{
  if (message.GetMessage() == GUI_MSG_CLICKED)
  {
    const int button = message.GetSenderId();
    if (button == BUTTON_CLOSE)
    {
      Close();
      return true;
    }
    if (button == BUTTON_AGAIN)
    {
      Begin();
      return true;
    }
    if (button == BUTTON_NO)
    {
      CHadesWeb::Get().Answer(std::nullopt);
      return true;
    }
    if (const auto level = AsLevel(button - BUTTON_LEVEL))
    {
      CHadesWeb::Get().Answer(level);
      return true;
    }
  }
  return CGUIDialogHadesOverlay::OnMessage(message);
}

// ---------------------------------------------------------------------------------------------- the phones

namespace
{
struct Row
{
  std::string text;
  std::string more;
};

//! \param current the one that it is now, with a mark; focused: where it begins, with none
int Choose(const std::string& heading, const std::vector<Row>& rows, int current = -1, int focused = -1)
{
  auto* dialog =
      CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
  if (!dialog)
    return -1;
  dialog->Reset();
  dialog->SetHeading(CVariant{heading});
  dialog->SetUseDetails(true);
  for (const Row& row : rows)
  {
    CFileItem item(row.text);
    item.SetLabel2(row.more);
    dialog->Add(item);
  }
  if (current >= 0)
    dialog->SetSelected(current);
  if (focused >= 0)
    dialog->SetFocusedRow(std::min(focused, static_cast<int>(rows.size()) - 1));
  dialog->Open();
  const int chosen = dialog->IsConfirmed() ? dialog->GetSelectedItem() : -1;
  return chosen < static_cast<int>(rows.size()) ? chosen : -1;
}

std::string When(int64_t seconds)
{
  return CDateTime(static_cast<time_t>(seconds)).GetAsLocalizedDateTime(false, false);
}

std::string About(const Phone& phone)
{
  std::string text = CHadesWeb::LevelName(phone.level);
  if (phone.level == Level::GUEST && phone.since)
    text += " · " + StringUtils::Format(Text(66336), When(phone.since + GUEST_LASTS));
  else if (phone.used)
    text += " · " + StringUtils::Format(Text(66334), When(phone.used));
  return text;
}

void ChangeLevel(const Phone& phone)
{
  std::vector<Row> rows;
  for (int level = static_cast<int>(Level::GUEST); level <= static_cast<int>(Level::ADMINISTER); ++level)
    rows.push_back({CHadesWeb::LevelName(static_cast<Level>(level)), Text(66315 + level)});
  const int chosen = Choose(NameOf(phone.name), rows, static_cast<int>(phone.level) - 1);
  const auto level = AsLevel(chosen + 1);
  if (chosen < 0 || !level || *level == phone.level)
    return;
  // (a phone does not make another one an administrator)
  if (*level == Level::ADMINISTER && CInputLevel::FromPhone())
    return Toast(Text(66341));
  CHadesWeb::Get().SetLevel(phone.id, *level);
}

//! One of them, until whoever is there goes back to the list or the phone is not in it any longer
void Change(const PhoneId& id)
{
  for (int row = 0;;)
  {
    CHadesWeb::Get().Settle();
    const std::vector<Phone> phones = CHadesWeb::Get().Phones();
    const auto phone = std::ranges::find(phones, id, &Phone::id);
    if (phone == phones.end())
      return;
    const std::string name = NameOf(phone->name);
    row = Choose(name, {{Text(66330), CHadesWeb::LevelName(phone->level)}, {Text(118), name}, {Text(66332), Text(66337)}}, -1, row);
    switch (row)
    {
      case 0:
        ChangeLevel(*phone);
        break;
      case 1:
      {
        std::string text = phone->name;
        if (CGUIKeyboardFactory::ShowAndGetInput(text, CVariant{Text(118)}, false))
          CHadesWeb::Get().Rename(id, text);
        break;
      }
      case 2:
        CHadesWeb::Get().Remove(id);
        return;
      default:
        return;
    }
  }
}

//! What the list says of a key made on another computer (WebKey.h), until a phone comes with it and after
Row AboutKey(const KEY::Lock& key)
{
  if (key.phones.All().empty())
    return {Text(67005), Text(67009)};
  return {NameOf(key.phones.All().front().name), Text(67010)};
}
} // namespace

void CGUIDialogHadesPhone::ShowPhones()
{
  // (each step goes back to the one before it, as it is after what was changed)
  for (int row = 0;;)
  {
    CHadesWeb::Get().Settle();
    const std::vector<Phone> phones = CHadesWeb::Get().Phones();
    const std::vector<ActionKey> keys = CHadesWeb::Get().Keys();
    // (of a door of its own, but it is here where somebody looks for who gets in)
    auto rescue = KEY::Now();
    if (rescue && !rescue->secret && rescue->phones.All().empty())
      rescue.reset();
    if (phones.empty() && keys.empty() && !rescue)
      return Toast(Text(66329));
    std::vector<Row> rows;
    for (const Phone& phone : phones)
      rows.push_back({NameOf(phone.name), About(phone)});
    for (const ActionKey& key : keys)
      rows.push_back({key.name, Text(66355)});
    if (rescue)
      rows.push_back(AboutKey(*rescue));
    if (rows.size() > 1)
      rows.push_back({Text(66333), Text(66357)});
    row = Choose(Text(66304), rows, -1, row);
    if (row < 0)
      return;
    const auto chosen = static_cast<size_t>(row);
    if (chosen < phones.size())
      Change(phones[chosen].id);
    else if (chosen - phones.size() < keys.size())
    {
      const ActionKey& key = keys[chosen - phones.size()];
      if (CGUIDialogYesNo::ShowAndGetInput(CVariant{Text(66304)}, CVariant{StringUtils::Format(Text(66356), key.name)}))
        CHadesWeb::Get().RemoveKey(key.id);
    }
    else if (rescue && chosen == phones.size() + keys.size())
    {
      if (CGUIDialogYesNo::ShowAndGetInput(CVariant{AboutKey(*rescue).text}, CVariant{Text(67011)}))
        KEY::Remove();
    }
    else if (CGUIDialogYesNo::ShowAndGetInput(CVariant{Text(66333)}, CVariant{Text(66338)}))
    {
      for (const Phone& phone : phones)
        CHadesWeb::Get().Remove(phone.id);
      for (const ActionKey& key : keys)
        CHadesWeb::Get().RemoveKey(key.id);
      if (rescue)
        KEY::Remove();
    }
  }
}
