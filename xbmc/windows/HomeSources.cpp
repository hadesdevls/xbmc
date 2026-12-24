/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "GUIWindowHome.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "GUIInfoManager.h"
#include "GUIPassword.h"
#include "HomePins.h"
#include "MediaSource.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "addons/AddonEvents.h"
#include "addons/AddonManager.h"
#include "addons/PluginSource.h"
#include "addons/Skin.h"
#include "addons/addoninfo/AddonType.h"
#include "dialogs/GUIDialogSelect.h"
#include "favourites/FavouritesService.h"
#include "favourites/FavouritesURL.h"
#include "filesystem/PluginRequest.h"
#include "guilib/GUIBaseContainer.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIListContainer.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "guilib/guiinfo/GUIInfo.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "guilib/listproviders/DirectoryProvider.h"
#include "messaging/ApplicationMessenger.h"
#include "profiles/ProfileManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/MediaSourceSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/Digest.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"

#include <algorithm>
#include <atomic>
#include <string>
#include <utility>
#include <vector>

using namespace KODI::HOME;

namespace
{
constexpr int ID_MENU = 9000;
constexpr int ID_RECENT = 28104;
constexpr int ID_SHORTCUTS = 28105;
constexpr int ID_SOURCE = 28112;
constexpr int ID_ROW = 28113;

struct Source
{
  std::string key;
  std::string label;
  std::string icon;
  std::string url;
  bool favourite;
};

std::string Text(int id)
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
}

int ActiveProfile()
{
  auto* gui = CServiceBroker::GetGUI();
  if (!gui || gui->GetWindowManager().IsSwitchingProfile())
    return -1;
  const auto skin = gui->GetSkinInfo();
  if (!skin || skin->ID() != "skin.hades")
    return -1;
  const auto manager = CServiceBroker::GetSettingsComponent()->GetProfileManager();
  const auto& profile = manager->GetCurrentProfile();
  if ((profile.videoLocked() || profile.addonmanagerLocked() || profile.filesLocked()) &&
      !g_passwordManager.IsMasterLockUnlocked(false))
    return -1;
  return profile.getId();
}

int Setting(ADDON::CSkinInfo& skin, int profile)
{
  return skin.TranslateString("hades.home.sources." + std::to_string(profile));
}

std::optional<Pins> ReadPins(int profile)
{
  if (profile < 0 || ActiveProfile() != profile)
    return std::nullopt;
  auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
  return Pins::Parse(skin->GetString(Setting(*skin, profile)));
}

std::string Key(const std::string& path)
{
  using KODI::UTILITY::CDigest;
  auto key = CDigest::Calculate(CDigest::Type::SHA256, path);
  StringUtils::ToLower(key);
  return key;
}

bool WindowMatches(int condition, int window)
{
  using KODI::GUILIB::GUIINFO::CGUIInfo;
  const auto& controls =
      CServiceBroker::GetGUI()->GetInfoManager().GetInfoProviders().GetGUIControlsInfoProvider();
  bool matches = false;
  return controls.GetBool(matches, nullptr, WINDOW_HOME, CGUIInfo(condition, window)) && matches;
}

std::string ItemKey(const std::shared_ptr<CGUIListItem>& item)
{
  const auto* file = dynamic_cast<const CFileItem*>(item.get());
  return file && !file->GetPath().empty() ? Key(file->GetPath()) : std::string{};
}

// A provider can change the order, remove an item or return the same path twice.
// Only a unique match in both listings identifies the card we left.
// A wrap list would wrap absolute offsets as well, so accept only the normal list.
int FindItem(const CGUIListContainer& list, const std::string& key)
{
  int match = -1;
  for (int i = 0; auto item = list.GetListItem(i, INFOFLAG_LISTITEM_ABSOLUTE); ++i)
  {
    if (ItemKey(item) != key)
      continue;
    if (match >= 0)
      return -1;
    match = i;
  }
  return match;
}

bool Unlocked(CURL path)
{
  if (g_passwordManager.IsMasterLockUnlocked(false))
    return true;
  auto* shares = CMediaSourceSettings::GetInstance().GetSources("video");
  if (!shares)
    return false;
  // Match the folder (not its parent) without logging the plug-in's query.
  path.SetOptions("");
  bool byName = false;
  const int index = CUtil::GetMatchingSource(path.Get(), *shares, byName);
  return index < 0 || (index < static_cast<int>(shares->size()) &&
                       !(*shares)[index].GetLockInfo().IsLocked());
}

// Read only the enabled extensions and the current profile's favourites.
// Never execute a favourite or ask a plug-in for a listing to build this menu.
std::vector<Source> Sources()
{
  std::vector<Source> sources;
  ADDON::VECADDONS plugins;
  CServiceBroker::GetAddonMgr().GetAddons(plugins, ADDON::AddonType::PLUGIN);
  for (const auto& addon : plugins)
  {
    const auto* plugin = dynamic_cast<const ADDON::CPluginSource*>(addon.get());
    if (!plugin || !plugin->Provides(ADDON::CPluginSource::Content::VIDEO))
      continue;
    CURL root("plugin://" + addon->ID() + "/");
    if (!Unlocked(root))
      continue;
    if (plugin->ProvidesSeveral())
      root.SetOptions("?content_type=video");
    const auto icon = addon->Icon();
    const bool local = icon.starts_with("special://") || icon.starts_with('/');
    sources.push_back({Key(root.Get()), addon->Name(), local ? icon : "", root.Get(), false});
  }

  CFileItemList favourites;
  CServiceBroker::GetFavouritesService().GetAll(favourites);
  for (const auto& item : favourites)
  {
    if (!item)
      continue;
    const CFavouritesURL favourite(item->GetPath());
    if (!favourite.IsValid() || favourite.GetAction() != CFavouritesURL::Action::ACTIVATE_WINDOW ||
        favourite.GetWindowID() != WINDOW_VIDEO_NAV)
      continue;

    // ActivateWindow opens folders, including plug-in routes with no final slash.
    const auto& path = favourite.GetTarget();
    if (!path.starts_with("plugin://") || path.find_first_of("\r\n") != std::string::npos)
      continue;
    const CURL target(path);
    if (!target.GetDomain().empty() || !target.GetUserName().empty() ||
        !target.GetPassWord().empty() || target.HasPort() || !target.GetProtocolOptions().empty() ||
        !Unlocked(target))
      continue;
    const auto parent = std::ranges::find_if(sources, [&](const Source& source)
    {
      return !source.favourite && CURL(source.url).GetHostName() == target.GetHostName();
    });
    if (parent == sources.end())
      continue;
    const auto key = Key(target.Get());
    if (std::ranges::find(sources, key, &Source::key) != sources.end())
      continue;
    sources.push_back({key, parent->label + " / " + item->GetLabel(), parent->icon, target.Get(),
                       true});
  }
  std::ranges::sort(sources, {}, &Source::label);
  return sources;
}

int Select(int profile, const std::string& title, const std::vector<std::string>& entries,
           int selected = 0)
{
  if (profile != ActiveProfile() || entries.empty())
    return -1;
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto* dialog = manager.GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
  if (!dialog || dialog->IsActive())
    return -1;
  dialog->Reset();
  dialog->SetHeading(title);
  for (const auto& label : entries)
    dialog->Add(label);
  dialog->SetSelected(selected);
  dialog->Open();
  if (!dialog->IsConfirmed() || profile != ActiveProfile())
    return -1;
  const int choice = dialog->GetSelectedItem();
  return choice >= 0 && choice < static_cast<int>(entries.size()) ? choice : -1;
}

std::string View(const Pin& pin)
{
  return Text(pin.search ? 137 : (pin.row ? 535 : 111));
}

std::optional<Pins> Edit(int profile, const Pins& saved, size_t position)
{
  auto pins = saved;
  const auto sources = Sources();
  std::vector<std::string> entries;
  std::vector<const Source*> available;
  const Source* changed{nullptr};
  for (const auto& source : sources)
    if (pins.Find(source.key) == pins.Count())
      available.push_back(&source);

  for (size_t i = 0; i < pins.Count(); ++i)
  {
    auto it = std::ranges::find(sources, pins[i].key, &Source::key);
    entries.push_back((it == sources.end() ? Text(10005) : it->label) + " / " + View(pins[i]));
  }
  if (pins.Count() < Pins::MAX_PINS && !available.empty())
    entries.push_back(Text(15019));

  if (entries.empty())
  {
    Select(profile, Text(1037), {Text(284)});
    return std::nullopt;
  }

  int selected = Select(profile, Text(31040), entries, position > 0 ? position - 1 : 0);
  if (selected < 0)
    return std::nullopt;
  const auto index = static_cast<size_t>(selected);
  if (index == pins.Count())
  {
    std::vector<std::string> labels;
    for (const auto* source : available)
      labels.push_back(source->label);
    const int choice = Select(profile, Text(1037) + " / " + Text(1036), labels);
    if (choice < 0)
      return std::nullopt;
    std::vector<std::string> modes{Text(111), Text(535)};
    if (available[choice]->favourite)
      modes.push_back(Text(137));
    const int mode = Select(profile, labels[choice], modes);
    changed = available[choice];
    if (mode < 0 || !pins.Add({changed->key, mode == 1, mode == 2}))
      return std::nullopt;
  }
  else
  {
    std::vector<Pins::Edit> edits;
    std::vector<std::string> labels;
    const auto source = std::ranges::find(sources, pins[index].key, &Source::key);
    if (source != sources.end())
    {
      if (pins[index].row || pins[index].search)
      {
        labels.push_back(Text(111));
        edits.push_back(Pins::Edit::SHORTCUT);
      }
      if (!pins[index].row)
      {
        labels.push_back(Text(535));
        edits.push_back(Pins::Edit::ROW);
      }
      if (source->favourite && !pins[index].search)
      {
        labels.push_back(Text(137));
        edits.push_back(Pins::Edit::SEARCH);
      }
    }
    if (index > 0)
    {
      labels.push_back(Text(13332));
      edits.push_back(Pins::Edit::UP);
    }
    if (index + 1 < pins.Count())
    {
      labels.push_back(Text(13333));
      edits.push_back(Pins::Edit::DOWN);
    }
    labels.push_back(Text(1210));
    edits.push_back(Pins::Edit::REMOVE);
    const int choice = Select(profile, entries[index], labels);
    if (choice < 0 || !pins.Change(index, edits[choice]))
      return std::nullopt;
    if (edits[choice] == Pins::Edit::ROW || edits[choice] == Pins::Edit::SHORTCUT ||
        edits[choice] == Pins::Edit::SEARCH)
      changed = &*source;
  }

  // A modal dialog can outlive a favourite, permission or plug-in. Missing
  // entries can still be removed and reordered, but cannot be enabled.
  if (changed)
  {
    const auto current = Sources();
    const auto it = std::ranges::find(current, changed->key, &Source::key);
    if (it == current.end() || it->favourite != changed->favourite)
      return std::nullopt;
  }
  return pins;
}

// A search shortcut is a folder chosen by the user. Open it exactly as the
// video window would. The plug-in decides whether and how to ask for text.
void OpenSearch(int profile, const Pins& saved)
{
  if (!saved.HasSearch())
    return;
  auto choices = [](const auto& sources, const Pins& pins)
  {
    std::vector<Source> result;
    for (size_t i = 0; i < pins.Count(); ++i)
    {
      if (!pins[i].search)
        continue;
      const auto it = std::ranges::find(sources, pins[i].key, &Source::key);
      if (it != sources.end() && it->favourite)
        result.push_back(*it);
    }
    return result;
  };
  auto available = choices(Sources(), saved);
  if (available.empty())
  {
    Select(profile, Text(137), {Text(10005)});
    return;
  }
  if (available.size() > 1)
  {
    std::vector<std::string> labels;
    for (const auto& item : available)
      labels.push_back(item.label);
    const int choice = Select(profile, Text(137), labels);
    const auto pins = ReadPins(profile);
    if (choice < 0 || !pins || pins->Save() != saved.Save())
      return;
    const auto key = available[choice].key;
    available = choices(Sources(), *pins);
    if (choice >= static_cast<int>(available.size()) || available[choice].key != key)
      return;
    std::swap(available[choice], available.front());
  }
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  if (profile == ActiveProfile() && manager.GetActiveWindow() == WINDOW_HOME)
    manager.ActivateWindow(WINDOW_VIDEO_NAV,
                           std::vector<std::string>{available.front().url, "return", "search"});
}
} // namespace

// Event callbacks never access controls. FrameMove retires a changed source on the GUI thread.
class CHomeSourceWatch
{
public:
  explicit CHomeSourceWatch(const Source& source) : m_favourite(source.favourite)
  {
    CServiceBroker::GetAddonMgr().Events().Subscribe(
        this, [this, id = CURL(source.url).GetHostName()](const ADDON::AddonEvent& event)
        {
          if (id == event.addonId && (typeid(event) == typeid(ADDON::AddonEvents::Disabled) ||
                                      typeid(event) == typeid(ADDON::AddonEvents::ReInstalled) ||
                                      typeid(event) == typeid(ADDON::AddonEvents::UnInstalled) ||
                                      typeid(event) == typeid(ADDON::AddonEvents::MetadataChanged)))
            m_changed = true;
        });
    if (m_favourite)
      CServiceBroker::GetFavouritesService().Events().Subscribe(
          this, [this](const CFavouritesService::FavouritesUpdated&) { m_changed = true; });
  }

  ~CHomeSourceWatch()
  {
    if (m_favourite)
      CServiceBroker::GetFavouritesService().Events().Unsubscribe(this);
    CServiceBroker::GetAddonMgr().Events().Unsubscribe(this);
  }

  bool Changed() const { return m_changed; }

private:
  const bool m_favourite;
  std::atomic_bool m_changed{false};
};

void CGUIWindowHome::SourceMessage(const CGUIMessage& message)
{
  if (message.GetMessage() == GUI_MSG_FOCUSED && message.GetControlId() != ID_SOURCE)
    m_restoreItem.clear();

  // PreviousWindow sends WINDOW_INVALID and names the departing window in
  // Window.Previous. A new activation (including startup) cannot satisfy both.
  if (m_sourceReturn && message.GetMessage() == GUI_MSG_WINDOW_INIT)
    m_sourceReturn->returning = message.GetParam1() == WINDOW_INVALID &&
                                message.GetParam2() == GetID() &&
                                WindowMatches(WINDOW_PREVIOUS, m_sourceReturn->window);
}

void CGUIWindowHome::InitSources()
{
  const auto back = std::move(m_sourceReturn);
  ClearSources();
  m_sourceProfile = ActiveProfile();
  if (m_sourceProfile >= 0)
  {
    const bool restore = back && back->returning && back->profile == m_sourceProfile;
    ShowSource(0, false, restore ? &*back : nullptr);
  }
}

void CGUIWindowHome::DetachSource()
{
  m_restoreItem.clear();
  if (m_sourcePosition)
  {
    if (auto* list = dynamic_cast<CGUIBaseContainer*>(GetControl(ID_ROW)))
    {
      // A label reset alone leaves the numeric cursor for the next source or profile.
      if (list->GetSelectedItem() > 0)
      {
        CGUIMessage first(GUI_MSG_ITEM_SELECT, GetID(), ID_ROW, 0);
        list->OnMessage(first);
      }
      // Containers ignore a label reset while they still have a provider.
      list->SetListProvider(nullptr);
      CGUIMessage reset(GUI_MSG_LABEL_RESET, GetID(), ID_ROW);
      list->OnMessage(reset);
    }
    m_sourceWatch.reset();
    SetProperty("Hades.Home.Index", "");
    SetProperty("Hades.Home.Type", "");
    SetProperty("Hades.Home.Label", "");
    SetProperty("Hades.Home.Icon", "");
    m_sourcePosition = 0;
    m_sourceKey.clear();
  }
}

void CGUIWindowHome::ClearSources(int nextWindowID)
{
  m_sourceReturn.reset();
  // After a close animation, AfterRender calls Close(true) without the destination.
  // CloseWindowSync still has Window.Next set until the animation finishes.
  if (m_sourceWatch && nextWindowID == 0 && WindowMatches(WINDOW_NEXT, WINDOW_VIDEO_NAV))
    nextWindowID = WINDOW_VIDEO_NAV;
  const bool video = nextWindowID == WINDOW_VIDEO_NAV || nextWindowID == WINDOW_FULLSCREEN_VIDEO;
  if (m_sourceWatch && video && CurrentSource())
  {
    const int id = GetFocusedControlID();
    if (id == ID_ROW || id == ID_SOURCE)
    {
      const bool row = GetProperty("Hades.Home.Type").asString() == "row";
      SourceReturn back{m_sourceProfile, nextWindowID, row, m_sourceKey, {}};
      if (id == ID_ROW && row)
      {
        const auto* list = dynamic_cast<CGUIListContainer*>(GetControl(ID_ROW));
        if (list)
        {
          const auto key = ItemKey(list->GetListItem(0));
          if (!key.empty() && FindItem(*list, key) == list->GetSelectedItem())
            back.item = key;
        }
      }
      m_sourceReturn = std::move(back);
    }
  }
  DetachSource();
  if (m_sourceProfile >= 0)
  {
    SetProperty("Hades.Home.Count", "");
    SetProperty("Hades.Home.Search", "");
  }
  m_sourceProfile = -1;
  m_sourceFocus = 0;
}

bool CGUIWindowHome::CurrentSource() const
{
  return m_sourceProfile >= 0 && ActiveProfile() == m_sourceProfile &&
         (!m_sourceWatch || !m_sourceWatch->Changed());
}

void CGUIWindowHome::ShowSource(size_t position, bool focus, const SourceReturn* back)
{
  DetachSource();
  const auto pins = ReadPins(m_sourceProfile);
  const size_t count = pins ? pins->Count() : 0;
  SetProperty("Hades.Home.Count", count ? std::to_string(count) : "");
  SetProperty("Hades.Home.Search", pins && pins->HasSearch() ? "1" : "");
  m_sourceFocus = focus ? 3 : 0;
  if (back)
  {
    const size_t index = pins ? pins->Find(back->source) : count;
    if (index == count || (*pins)[index].row != back->row)
      return;
    position = index + 1;
  }
  if (!position || position > count)
    return;

  m_sourcePosition = position;
  m_sourceKey = (*pins)[position - 1].key;
  SetProperty("Hades.Home.Index", std::to_string(position));
  const auto sources = Sources();
  auto source = std::ranges::find(sources, m_sourceKey, &Source::key);
  if (source == sources.end())
  {
    if (back)
      DetachSource();
    else
      SetProperty("Hades.Home.Label", Text(10005));
    return;
  }

  m_sourceWatch = std::make_shared<CHomeSourceWatch>(*source);
  const bool row = (*pins)[position - 1].row;
  SetProperty("Hades.Home.Label", source->label);
  SetProperty("Hades.Home.Icon", source->icon);
  SetProperty("Hades.Home.Type", row ? "row" : "shortcut");
  if (back)
  {
    m_lastControlID = ID_SOURCE;
    m_restoreItem = back->item;
    m_enableFrames = 3;
  }
  if (row && CurrentSource())
  {
    if (auto* list = dynamic_cast<CGUIBaseContainer*>(GetControl(ID_ROW)))
      list->SetListProvider(std::make_unique<CDirectoryProvider>(
          source->url, GetID(), std::make_shared<CPluginRequest>(),
          std::vector<std::shared_ptr<const CFileItem>>{}));
  }
}

void CGUIWindowHome::RestoreSourceItem()
{
  const auto& windows = CServiceBroker::GetGUI()->GetWindowManager();
  auto* list = dynamic_cast<CGUIListContainer*>(GetControl(ID_ROW));
  if (!list || GetFocusedControlID() != ID_SOURCE || windows.GetActiveWindow() != GetID() ||
      windows.HasModalDialog(true))
  {
    m_restoreItem.clear();
    return;
  }

  // A finished job can still be waiting for the container to fetch its items.
  // The skin enables the row on the next visibility pass.
  if (list->GetCondition(CONTAINER_ISUPDATING, 0))
    return;
  if (m_enableFrames && !list->CanFocus() && list->GetListItem(0))
  {
    --m_enableFrames;
    return;
  }
  const auto key = std::exchange(m_restoreItem, {});
  const int index = FindItem(*list, key);
  if (index < 0 || !list->CanFocus())
    return;
  CGUIMessage select(GUI_MSG_ITEM_SELECT, GetID(), ID_ROW, index);
  list->OnMessage(select);
  CGUIMessage focus(GUI_MSG_SETFOCUS, GetID(), ID_ROW);
  OnMessage(focus);
}

bool CGUIWindowHome::DeferDefaultFocus(int previousControl)
{
  // Visiting the menu during a row change queues its onfocus action,
  // which would clear the new section after FrameMove selects it.
  return m_sourcePosition &&
         (m_sourceFocus || (previousControl == ID_ROW && GetFirstFocusableControl(ID_SOURCE)));
}

void CGUIWindowHome::FrameMove()
{
  if (m_sourcePosition && !CurrentSource())
    ShowSource(0, true);
  else if (!m_restoreItem.empty())
    RestoreSourceItem();
  else if (m_sourcePosition && !m_sourceFocus && GetFocusedControlID() == ID_ROW)
  {
    const auto* list = dynamic_cast<CGUIBaseContainer*>(GetControl(ID_ROW));
    if (!list || !list->CanFocus())
      m_sourceFocus = 3;
  }

  // Visibility follows a skin action on the next frame. Never leave focus on a hidden list.
  if (m_sourceFocus)
  {
    --m_sourceFocus;
    int id = 0;
    if (m_sourcePosition)
    {
      if (GetFirstFocusableControl(ID_SOURCE))
        id = ID_SOURCE;
    }
    else if (GetFirstFocusableControl(ID_RECENT))
      id = ID_RECENT;
    else if (GetFirstFocusableControl(ID_SHORTCUTS))
      id = ID_SHORTCUTS;

    if (id || !m_sourceFocus)
    {
      m_sourceFocus = 0;
      CGUIMessage focus(GUI_MSG_SETFOCUS, GetID(), id ? id : ID_MENU);
      OnMessage(focus);
    }
  }
}

void CGUIWindowHome::HadesHome(std::string_view operation)
{
  if (m_editingSources || !CServiceBroker::GetAppMessenger()->IsProcessThread())
    return;
  const int profile = ActiveProfile();
  if (profile < 0)
    return;
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  const int window = manager.GetActiveWindow();
  if (window != WINDOW_HOME && !(operation == "edit" && window == WINDOW_SKIN_SETTINGS))
    return;
  if (window == WINDOW_HOME && profile != m_sourceProfile)
    return;

  m_restoreItem.clear();
  auto pins = ReadPins(profile);
  if (!pins)
    return;
  if (operation == "edit")
  {
    if (!g_passwordManager.CheckMenuLock(WINDOW_SETTINGS_MENU))
      return;
    auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
    m_editingSources = true;
    auto edited = Edit(profile, *pins, m_sourcePosition);
    m_editingSources = false;
    if (!edited || profile != ActiveProfile() || window != manager.GetActiveWindow() ||
        skin != CServiceBroker::GetGUI()->GetSkinInfo())
      return;
    const int setting = Setting(*skin, profile);
    if (skin->GetString(setting) != pins->Save())
      return; // The settings changed while a dialog was open.
    skin->SetString(setting, edited->Save());
    if (window == WINDOW_HOME)
      ShowSource(edited->Restore(m_sourceKey, m_sourcePosition), true);
    return;
  }

  if (operation == "search")
  {
    OpenSearch(profile, *pins);
    return;
  }
  if (operation == "clear" || operation == "back")
  {
    if (m_sourcePosition)
      ShowSource(0, operation == "back");
    return;
  }
  if (operation == "next" || operation == "previous")
  {
    if (pins->Count())
      ShowSource(pins->Step(m_sourcePosition, operation == "next"), true);
    return;
  }
  if (operation == "open" && CurrentSource() && m_sourcePosition &&
      m_sourcePosition <= pins->Count() && (*pins)[m_sourcePosition - 1].key == m_sourceKey)
  {
    const auto sources = Sources();
    const auto source = std::ranges::find(sources, m_sourceKey, &Source::key);
    if (source != sources.end() && CurrentSource())
      manager.ActivateWindow(WINDOW_VIDEO_NAV, std::vector<std::string>{source->url, "return"});
  }
}
