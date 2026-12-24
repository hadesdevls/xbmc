/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HadesPanelActions.h"

#include "GUIPassword.h"
#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/Interface/StreamInfo.h"
#include "dialogs/GUIDialogHadesScopes.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogPlayerProcessInfo.h"
#include "dialogs/GUIDialogSelect.h"
#include "dialogs/GUIDialogYesNo.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIControl.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/TextureFormats.h"
#include "guilib/WindowIDs.h"
#include "pictures/Picture.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/dialogs/GUIDialogSettingsBase.h"
#include "settings/lib/Setting.h"
#include "utils/PlaybackReport.h"
#include "utils/PlaybackWatch.h"
#include "utils/QrCode.h"
#include "utils/StringUtils.h"
#include "utils/TimeFormat.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "video/dialogs/GUIDialogVideoSettings.h"
#include "view/ViewStateSettings.h"

#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <memory>
#include <system_error>
#include <utility>
#include <vector>

using KODI::UTILS::CPlaybackWatch;
namespace REMEDY = KODI::UTILS::REMEDY;
namespace QR = KODI::UTILS::QR;

namespace
{
//! The Playback page and its button "Share this playback" (DialogPlayerProcessInfo.xml)
constexpr int PLAYBACK_PAGE = 5554;
constexpr int SHARE_BUTTON = 5702;

bool g_shareWaits = false;
int g_focusTries = 0;
std::string g_shareImage;

std::string Text(uint32_t id)
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
}

CGUIWindow* Home()
{
  auto* gui = CServiceBroker::GetGUI();
  return gui ? gui->GetWindowManager().GetWindow(WINDOW_HOME) : nullptr;
}

std::shared_ptr<CSettings> Settings()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  return component ? component->GetSettings() : nullptr;
}

//! The setting, where it can be changed now and the level of settings that is chosen shows it
std::shared_ptr<CSetting> Usable(const std::string& id)
{
  const auto settings = Settings();
  const auto setting = settings ? settings->GetSetting(id) : nullptr;
  if (!setting || !setting->IsVisible() || !setting->IsEnabled() ||
      setting->GetLevel() > CViewStateSettings::GetInstance().GetSettingLevel())
    return nullptr;
  return setting;
}

//! The words of a setting, as the settings show them: those of Hades are translated in Estuary
std::string SettingText(uint32_t id)
{
  return CGUIDialogSettingsBase::SettingText(id);
}

std::string ValueText(const CSetting& setting)
{
  if (setting.GetType() == SettingType::Boolean)
    return Text(static_cast<const CSettingBool&>(setting).GetValue() ? 16041 : 351);
  if (setting.GetType() == SettingType::Integer)
  {
    const auto& number = static_cast<const CSettingInt&>(setting);
    for (const auto& option : number.GetTranslatableOptions())
      if (option.value == number.GetValue())
        return SettingText(option.label);
  }
  return {};
}

//! The place in the list of the choice that was made; -1: none, or closed another way
int Choose(const std::string& heading, const std::vector<std::string>& words, int current)
{
  auto* gui = CServiceBroker::GetGUI();
  auto* dialog =
      gui ? gui->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT) : nullptr;
  if (!dialog)
    return -1;
  dialog->Reset();
  dialog->SetHeading(CVariant{heading});
  for (const std::string& word : words)
    dialog->Add(word);
  if (current >= 0)
    dialog->SetSelected(current);
  dialog->Open();
  const int chosen = dialog->IsConfirmed() ? dialog->GetSelectedItem() : -1;
  return chosen < static_cast<int>(words.size()) ? chosen : -1;
}

//! \return it was changed
bool Change(const std::shared_ptr<CSetting>& setting)
{
  const std::string name = SettingText(setting->GetLabel());
  if (setting->GetType() == SettingType::Boolean)
  {
    const auto toggle = std::static_pointer_cast<CSettingBool>(setting);
    const bool on = toggle->GetValue();
    const std::string text = SettingText(setting->GetHelp()) + "[CR][CR]" + ValueText(*setting);
    return CGUIDialogYesNo::ShowAndGetInput(CVariant{name}, CVariant{text}, CVariant{""},
                                            CVariant{""}, CVariant{Text(222)},
                                            CVariant{Text(on ? 24021 : 24022)}) &&
           toggle->SetValue(!on);
  }
  if (setting->GetType() != SettingType::Integer)
    return false;
  const auto number = std::static_pointer_cast<CSettingInt>(setting);
  const auto& options = number->GetTranslatableOptions();
  std::vector<std::string> words;
  int current = -1;
  for (const auto& option : options)
  {
    if (option.value == number->GetValue())
      current = static_cast<int>(words.size());
    words.push_back(SettingText(option.label));
  }
  const int chosen = Choose(name, words, current);
  return chosen >= 0 && chosen != current && number->SetValue(options[chosen].value);
}

//! The code as a picture of its own, 8 pixels a module
std::string SaveCode(const std::string& text)
{
  const QR::Code code = QR::Encode(text);
  if (code.size == 0)
    return {};
  constexpr int MODULE = 8;
  const int modules = code.size + 2 * QR::QUIET_ZONE;
  const int side = modules * MODULE;
  std::vector<uint32_t> pixels(static_cast<size_t>(side) * side, 0xFFFFFFFF);
  for (int y = 0; y < code.size * MODULE; ++y)
    for (int x = 0; x < code.size * MODULE; ++x)
      if (code.At(x / MODULE, y / MODULE))
        pixels[static_cast<size_t>(y + QR::QUIET_ZONE * MODULE) * side + x +
               QR::QUIET_ZONE * MODULE] = 0xFF000000;
  // (a name of its own each time: the textures are kept by theirs)
  const std::string path = StringUtils::Format("special://temp/hades-share-{}.png",
                                               std::chrono::steady_clock::now().time_since_epoch() /
                                                   std::chrono::milliseconds(1));
  if (!CPicture::CreateThumbnailFromSurface(reinterpret_cast<const unsigned char*>(pixels.data()),
                                            side, side, side * 4, path))
    return {};
  return path;
}

std::string Report(const CGUIWindow& home)
{
  auto& cache = CServiceBroker::GetDataCacheCore();
  const CPlaybackWatch& watch = CPlaybackWatch::Get();
  VideoStreamInfo stream;
  if (const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>())
    player->GetVideoStreamInfo(CURRENT_STREAM, stream);
  const auto get = [&](std::string_view key) -> std::string
  {
    if (key.starts_with("hades."))
      return home.GetProperty(std::string(key)).asString();
    if (key == "fps")
      return cache.GetVideoFps() > 0.0f ? StringUtils::Format("{:.3f} fps", cache.GetVideoFps())
                                        : "";
    if (key == "codec")
      return stream.codecName;
    if (key == "origin")
      return watch.OriginInEnglish();
    if (key == "average")
      return cache.GetFileBitRate() > 0
                 ? StringUtils::Format("{:.1f} Mb/s",
                                       static_cast<double>(cache.GetFileBitRate()) / 1e6)
                 : "";
    if (key == "played")
      return StringUtils::SecondsToTimeString(std::lround(watch.Ledger().Played()),
                                              TIME_FORMAT_H_MM_SS);
    if (key == "lost")
    {
      const auto& ledger = watch.Ledger();
      return std::to_string(ledger.LostInAll()) +
             (ledger.Early() > 0
                  ? StringUtils::Format(" ({} at the start or after a jump)", ledger.Early())
                  : "");
    }
    if (key == "outofdata")
      return std::to_string(watch.Ledger().OutOfData());
    return {};
  };
  // (what version 20 of the code holds: a phone reads it from the sofa)
  return KODI::UTILS::PLAYBACK_REPORT::Compose(get, watch.EventsInEnglish(), QR::Capacity(20));
}

void Toast(const std::string& text)
{
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, Text(66135), text);
}

//! The page shows the code while its button has the focus, which a key does not give it: that page
//! first and then the button, each once it is drawn
void FocusShare()
{
  if (g_focusTries == 0)
    return;
  --g_focusTries;
  auto& windows = CServiceBroker::GetGUI()->GetWindowManager();
  for (const int id : {WINDOW_DIALOG_PLAYER_PROCESS_INFO, WINDOW_DIALOG_HADES_PLAYER_INFO})
  {
    CGUIWindow* window = windows.IsWindowActive(id) ? windows.GetWindow(id) : nullptr;
    if (!window)
      continue;
    const auto takes = [window](int control)
    {
      const CGUIControl* there = window->GetControl(control);
      return there && there->CanFocus();
    };
    const bool shown = takes(SHARE_BUTTON);
    if (shown)
      g_focusTries = 0;
    if (shown || takes(PLAYBACK_PAGE))
    {
      CGUIMessage focus(GUI_MSG_SETFOCUS, id, shown ? SHARE_BUTTON : PLAYBACK_PAGE);
      window->OnMessage(focus);
    }
  }
}

void Write()
{
  CGUIWindow* home = Home();
  if (!home)
    return;
  const std::string text = Report(*home);
  const std::string path = CHadesPanelActions::SaveReport("playback", text);
  if (path.empty())
  {
    Toast(Text(66020));
    return;
  }
  CHadesPanelActions::Closed(); // (the code of before)
  g_shareImage = SaveCode(text);
  // (on two lines: the folder, and the name in it)
  const size_t name = path.rfind('/') + 1;
  home->SetProperty("hades.share.file", path.substr(0, name) + "[CR]" + path.substr(name));
  home->SetProperty("hades.share.image", g_shareImage);
  g_focusTries = 4;
  FocusShare();
  CLog::Log(LOGINFO, "Player information: the text of the playback is in {} ({} bytes){}", path,
            text.size(), g_shareImage.empty() ? ", without its code" : "");
  Toast(StringUtils::Format(Text(66136), path));
}
} // namespace

std::string CHadesPanelActions::SaveReport(const std::string& what, const std::string& text)
{
  // where the reports of LibreELEC Hades go, which are shared over the network; else Kodi's own
  // folder of temporaries
  std::error_code error;
  const std::string folder = std::filesystem::is_directory("/storage/logfiles", error)
                                 ? "/storage/logfiles/"
                                 : "special://temp/";
  char date[32] = {};
  const std::time_t now = std::time(nullptr);
  std::tm local{};
  localtime_r(&now, &local);
  std::strftime(date, sizeof(date), "%Y%m%d-%H%M%S", &local);
  const std::string path =
      CSpecialProtocol::TranslatePath(folder + "hades-" + what + "-" + date + ".txt");
  XFILE::CFile file;
  if (!file.OpenForWrite(path, false) ||
      file.Write(text.data(), text.size()) != static_cast<ssize_t>(text.size()))
  {
    CLog::Log(LOGERROR, "The report could not be written to {}", path);
    return {};
  }
  return path;
}

CHadesPanelActions::Labels CHadesPanelActions::LabelsOf(const REMEDY::Remedy& remedy)
{
  switch (remedy.kind)
  {
    case REMEDY::Kind::SETTING:
      if (const auto setting = Usable(remedy.setting))
        return {SettingText(setting->GetLabel()), ValueText(*setting)};
      return {};
    case REMEDY::Kind::OUTPUT:
      return {CGUIDialogVideoSettings::DVOutputName(), {}};
    case REMEDY::Kind::UPSCALER:
      return {CGUIDialogVideoSettings::UpscalerScopeName(),
              CGUIDialogVideoSettings::UpscalerChoiceName()};
    case REMEDY::Kind::NONE:
      break;
  }
  return {};
}

void CHadesPanelActions::Remedy()
{
  const CGUIWindow* home = Home();
  if (!home)
    return;
  const std::string kind = home->GetProperty("hades.fix.kind").asString();
  if (kind == "output")
    CGUIDialogVideoSettings::SelectDVOutput();
  else if (kind == "upscaler")
    CGUIDialogVideoSettings::SelectUpscaler();
  if (kind != "setting")
    return;
  const auto setting = Usable(home->GetProperty("hades.fix.setting").asString());
  // (a profile whose settings are locked asks for its code, as the settings do)
  if (!setting || !g_passwordManager.CheckSettingLevelLock(setting->GetLevel(), true))
    return;
  if (!Change(setting))
  {
    CLog::Log(LOGINFO, "Player information: {} was looked at and stays as it is", setting->GetId());
    return;
  }
  Settings()->Save();
  CLog::Log(LOGINFO, "Player information: {} set to {}", setting->GetId(), setting->ToString());
  if (setting->GetId() !=
      CSettings::SETTING_VIDEOSCREEN_HADESHDRGMP) // (it says itself when it applies)
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info,
                                          SettingText(setting->GetLabel()), Text(66142));
}

void CHadesPanelActions::MiniLine()
{
  const auto settings = Settings();
  if (!settings)
    return;
  const int current = settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESMINILINE);
  const int chosen =
      Choose(Text(66128), {Text(351), Text(66130), Text(66131), Text(66132), Text(66133)}, current);
  if (chosen < 0 || chosen == current)
    return;
  settings->SetInt(CSettings::SETTING_VIDEOSCREEN_HADESMINILINE, chosen);
  settings->Save();
}

void CHadesPanelActions::Analyser()
{
  auto& windows = CServiceBroker::GetGUI()->GetWindowManager();
  for (const int id : {WINDOW_DIALOG_PLAYER_PROCESS_INFO, WINDOW_DIALOG_HADES_PLAYER_INFO})
    if (CGUIDialog* information = windows.GetDialog(id); information && information->IsDialogRunning())
      information->Close();
  const auto settings = Settings();
  const auto setting = settings ? settings->GetSetting(CGUIDialogHadesScopes::SETTING) : nullptr;
  if (!setting || !CGUIDialogHadesScopes::OverVideo())
    return;
  if (!settings->GetBool(CGUIDialogHadesScopes::SETTING))
  {
    if (!CGUIDialogYesNo::ShowAndGetInput(CVariant{CGUIUtils::GetHadesString(60750, 60750)},
                                          CVariant{67441}))
      return;
    // (a profile whose settings are locked, and that has not their code, has it this time)
    if (!g_passwordManager.CheckSettingLevelLock(setting->GetLevel(), true))
    {
      CGUIDialogHadesScopes::Ask();
      return;
    }
    settings->SetBool(CGUIDialogHadesScopes::SETTING, true);
    settings->Save();
  }
  CGUIDialogHadesScopes::Select(CGUIDialogHadesScopes::View::KEEP);
}

void CHadesPanelActions::Share()
{
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (!player || !player->IsPlayingVideo())
    return;
  auto& windows = CServiceBroker::GetGUI()->GetWindowManager();
  if (windows.IsWindowActive(WINDOW_DIALOG_PLAYER_PROCESS_INFO) ||
      windows.IsWindowActive(WINDOW_DIALOG_HADES_PLAYER_INFO))
  {
    Write();
    return;
  }
  g_shareWaits = true;
  // (that of the skin where it has the pages of Hades, on the page that has the code)
  windows.ActivateWindow(CGUIDialogPlayerProcessInfo::WindowOfHades(), "playback");
}

void CHadesPanelActions::Published()
{
  FocusShare();
  if (std::exchange(g_shareWaits, false))
    Write();
}

void CHadesPanelActions::Closed()
{
  g_shareWaits = false;
  g_focusTries = 0;
  if (!g_shareImage.empty())
    XFILE::CFile::Delete(g_shareImage);
  g_shareImage.clear();
  CGUIWindow* home = Home();
  if (home && !home->GetProperty("hades.share.file").empty())
  {
    home->SetProperty("hades.share.image", "");
    home->SetProperty("hades.share.file", "");
  }
}
