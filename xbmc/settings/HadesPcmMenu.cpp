/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HadesPcmMenu.h"

#include "FileItem.h"
#include "ServiceBroker.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAE.h"
#include "cores/AudioEngine/Utils/AEChannelInfo.h"
#include "dialogs/GUIDialogFileBrowser.h"
#include "dialogs/GUIDialogSelect.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "messaging/helpers/DialogHelper.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "profiles/ProfileManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "storage/MediaManager.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <algorithm>
#include <utility>

namespace AE::SOUND::MENU
{
using namespace KODI::MESSAGING;

std::string Label(uint32_t id)
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
}

std::string SpeakerName(AEChannel speaker)
{
  switch (speaker)
  {
    case AE_CH_FL:
      return Label(66722);
    case AE_CH_FR:
      return Label(66723);
    case AE_CH_FC:
      return Label(66724);
    case AE_CH_LFE:
      return Label(66725);
    case AE_CH_SL:
      return Label(66726);
    case AE_CH_SR:
      return Label(66727);
    case AE_CH_BL:
      return Label(66728);
    case AE_CH_BR:
      return Label(66729);
    default:
      return CAEChannelInfo::GetChName(speaker);
  }
}

std::string WithState(const std::string& name, bool on)
{
  return StringUtils::Format("{}   {}", name, Label(on ? 16041 : 351));
}

void Say(const std::string& title, const std::string& text)
{
  HELPERS::ShowOKDialogText(CVariant{title}, CVariant{text});
}

bool Ask(const std::string& title, const std::string& text)
{
  return HELPERS::ShowYesNoDialogText(CVariant{title}, CVariant{text}) ==
         HELPERS::DialogResponse::CHOICE_YES;
}

namespace
{
CGUIDialogSelect* List(const std::string& title)
{
  auto* gui = CServiceBroker::GetGUI();
  auto* list =
      gui ? gui->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT) : nullptr;
  if (!list)
    return nullptr;
  list->Reset();
  list->SetHeading(CVariant{title});
  return list;
}

int Open(CGUIDialogSelect& list, size_t count)
{
  list.Open();
  const int index = list.GetSelectedItem();
  return list.IsConfirmed() && index >= 0 && static_cast<size_t>(index) < count ? index : -1;
}
} // namespace

int Select(const std::string& title, const std::vector<Row>& rows, int focus)
{
  auto* list = List(title);
  if (!list)
    return -1;
  for (const auto& row : rows)
  {
    CFileItem item(row.label);
    item.SetLabel2(row.second);
    list->Add(item);
  }
  list->SetUseDetails(
      std::any_of(rows.begin(), rows.end(), [](const Row& row) { return !row.second.empty(); }));
  list->SetFocusedRow(focus);
  return Open(*list, rows.size());
}

int Pick(const std::string& title, const std::vector<std::string>& names, int inUse)
{
  auto* list = List(title);
  if (!list)
    return -1;
  for (const auto& name : names)
    list->Add(name);
  list->SetSelected(inUse);
  return Open(*list, names.size());
}

std::string PickFile(const std::string& title, const std::string& mask)
{
  static std::pair<Session, std::string> last;
  const auto session = SessionNow();
  if (last.first != session)
    last = {session, {}};
  std::vector<CMediaSource> drives;
  CServiceBroker::GetMediaManager().GetLocalDrives(drives);
  CServiceBroker::GetMediaManager().GetRemovableDrives(drives);
  auto path = last.second;
  if (!CGUIDialogFileBrowser::ShowAndGetFile(drives, mask, title, path))
    return {};
  last = {session, path};
  return CSpecialProtocol::TranslatePath(path);
}

Session SessionNow()
{
  auto* gui = CServiceBroker::GetGUI();
  if (!gui || gui->GetWindowManager().IsSwitchingProfile() ||
      gui->GetWindowManager().GetActiveWindow() == WINDOW_LOGIN_SCREEN)
    return {};
  return CSpecialProtocol::ProfileDirectory();
}

Session UserNow()
{
  const auto settings = CServiceBroker::GetSettingsComponent();
  const auto profiles = settings ? settings->GetProfileManager() : nullptr;
  return profiles && profiles->GetReadyProfileId() >= 0 ? SessionNow() : nullptr;
}

ActiveAE::CActiveAE* Engine()
{
  return dynamic_cast<ActiveAE::CActiveAE*>(CServiceBroker::GetActiveAE());
}

std::vector<AEChannel> SpeakersOf(const std::optional<Output>& output)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const int chosen = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CHANNELS);
  const CAEChannelInfo layout(
      static_cast<AEStdChLayout>(std::clamp<int>(chosen, AE_CH_LAYOUT_2_0, AE_CH_LAYOUT_7_1)));
  std::vector<AEChannel> speakers;
  for (unsigned int i = 0; i < layout.Count(); ++i)
    speakers.push_back(layout[i]);
  if (output)
    for (const auto speaker : output->speakers)
      if (std::find(speakers.begin(), speakers.end(), speaker) == speakers.end())
        speakers.push_back(speaker);
  return speakers;
}

namespace
{
std::string InProfile(const char* name, const std::string& whose)
{
  const auto file = CSpecialProtocol::TranslatePath(std::string("special://profile/") + name);
#if defined(TARGET_LINUX)
  return OwnFile(file, whose);
#else
  return file;
#endif
}
} // namespace

void TellNotSaved(const std::string& file)
{
  CLog::Log(LOGWARNING, "PCM sound: cannot save {}", file);
}

template<>
PEQ::Control& Of<PEQ::Equalizer>(ActiveAE::CActiveAE& engine)
{
  return engine.Equalizer();
}

template<>
ROOM::Control& Of<ROOM::Correction>(ActiveAE::CActiveAE& engine)
{
  return engine.Room();
}

template<>
SPEAKERS::Control& Of<SPEAKERS::Trimmed>(ActiveAE::CActiveAE& engine)
{
  return engine.Speakers();
}

template<>
std::string FileOf<PEQ::Equalizer>(const std::string& whose)
{
  return InProfile("hades-pcm-equalizer.txt", whose);
}

template<>
std::string FileOf<ROOM::Correction>(const std::string& whose)
{
  return InProfile("hades-pcm-room.bin", whose);
}

template<>
std::string FileOf<SPEAKERS::Trimmed>(const std::string& whose)
{
  return InProfile("hades-pcm-speakers.txt", whose);
}
} // namespace AE::SOUND::MENU
