/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "HomeSources.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "GUIInfoManager.h"
#include "GUIPassword.h"
#include "GUIWindowHadesRows.h"
#include "GUIWindowHadesSearch.h"
#include "GUIWindowHome.h"
#include "MediaSource.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "addons/AddonEvents.h"
#include "addons/AddonManager.h"
#include "addons/PluginSource.h"
#include "addons/Skin.h"
#include "addons/addoninfo/AddonType.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogSelect.h"
#include "favourites/FavouritesService.h"
#include "favourites/FavouritesURL.h"
#include "filesystem/File.h"
#include "filesystem/PluginDirectory.h"
#include "filesystem/PluginRequest.h"
#include "guilib/GUIBaseContainer.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIKeyboardFactory.h"
#include "guilib/GUIListContainer.h"
#include "guilib/GUITextLayout.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "guilib/guiinfo/GUIInfo.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "guilib/listproviders/DirectoryProvider.h"
#include "interfaces/generic/ScriptText.h"
#include "messaging/ApplicationMessenger.h"
#include "profiles/ProfileManager.h"
#include "settings/MediaSourceSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/CharsetConverter.h"
#include "utils/Digest.h"
#include "utils/SmallFile.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace std::chrono_literals;
using namespace KODI::HOME;

namespace
{
constexpr int ID_MENU = 9000;
constexpr int ID_RECENT = 28104;
constexpr int ID_SHORTCUTS = 28105;
constexpr int ID_SOURCE = 28112;
constexpr int ID_ROW = 28113;

constexpr const char* NOTES_FILE = "special://profile/hades-home.txt";
constexpr size_t MAX_NOTES_FILE = 1024 * 1024;
constexpr const char* SEARCHES_FILE = "special://profile/hades-searches.txt";
constexpr size_t MAX_SEARCHES_FILE = 16 * 1024;
constexpr size_t MAX_LABEL = 120;

// How long an answer of an add-on serves before going back to its row asks for another.
constexpr auto FRESH = 10min;

int Setting(ADDON::CSkinInfo& skin, int profile)
{
  return skin.TranslateString("hades.home.sources." + std::to_string(profile));
}

Notes ReadNotes()
{
  return Notes::Parse(KODI::UTILS::ReadSmallFile(NOTES_FILE, MAX_NOTES_FILE));
}

// The first page of Home has its folders one at a time. Those in the sections are of m_shelves.
std::optional<Pins> ReadFirstPage(int profile)
{
  const auto pins = ReadPins(profile);
  return pins ? std::make_optional(pins->FirstPage()) : std::nullopt;
}

// The same search whatever the case, also of letters with an accent and of other alphabets.
bool SameWords(const std::string& a, const std::string& b)
{
  std::wstring wideA;
  std::wstring wideB;
  if (!g_charsetConverter.utf8ToW(a, wideA, false) || !g_charsetConverter.utf8ToW(b, wideB, false))
    return a == b;
  StringUtils::ToLower(wideA);
  StringUtils::ToLower(wideB);
  return wideA == wideB;
}

void KeepSearch(int profile, const std::string& words)
{
  if (words.empty() || profile < 0 || profile != ActiveProfile() || PlainText(words) != words)
    return;
  auto searches = RecentSearches(profile);
  if (!searches.empty() && searches.front() == words)
    return;
  std::erase_if(searches, [&words](const std::string& other) { return SameWords(other, words); });
  searches.insert(searches.begin(), words);
  if (searches.size() > MAX_SEARCHES)
    searches.resize(MAX_SEARCHES);
  // Not to have it the next time is no reason to disturb this search.
  WriteSmallFile(SEARCHES_FILE, StringUtils::Join(searches, "\n") + "\n");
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

// A folder of a plug-in, as ActivateWindow opens it: with or without a final slash.
bool IsFolderOf(const CURL& target, const std::string& path)
{
  return PluginId(path) == target.GetHostName() && target.GetDomain().empty() &&
         target.GetUserName().empty() && target.GetPassWord().empty() && !target.HasPort() &&
         target.GetProtocolOptions().empty();
}

// A search that was just opened in its add-on, until the address of its results is known.
struct Opened
{
  int profile;
  Source source;
  std::string words;
  std::shared_ptr<CScriptText> text; //!< none until the add-on is run with it
  Row::Clock::time_point end;
};
std::unique_ptr<Opened> opened;

constexpr auto TEXT_LIMIT = 60s;
constexpr auto OPEN_LIMIT = 120s;

void SetAnswer(const Opened& search, const std::string& answer)
{
  const auto config = ReadConfig(search.profile);
  if (!config || config->pins.Find(search.source.key) == config->pins.Count())
    return;
  auto changed = *config;
  const auto* known = changed.notes.Find(search.source.url);
  Note note = known ? *known : Note{Note::Kind::NAME, search.source.url, {}, {}, {}};
  if (note.answer == answer)
    return;
  note.answer = answer;
  if (changed.notes.Set(std::move(note)))
    WriteConfig(search.profile, *config, std::move(changed));
}
} // namespace

namespace KODI::HOME
{
bool WriteSmallFile(const std::string& path, const std::string& data)
{
  if (data.empty())
    return !XFILE::CFile::Exists(path) || XFILE::CFile::Delete(path);

  const std::string part = path + ".new";
  XFILE::CFile file;
  if (!file.OpenForWrite(part, true))
    return false;
  const bool written = file.Write(data.data(), data.size()) == static_cast<ssize_t>(data.size());
  file.Flush();
  file.Close();
  if (written && XFILE::CFile::Rename(part, path))
    return true;
  XFILE::CFile::Delete(part);
  return false;
}

std::string Text(int id)
{
  return CGUIUtils::GetLocalizedString(id); // also those of the skin, which are kept apart
}

std::string PlainText(std::string text)
{
  CGUITextLayout::Filter(text);
  std::ranges::replace_if(text, [](unsigned char c) { return c < 0x20 || c == 0x7f; }, ' ');
  if (text.size() > MAX_LABEL)
  {
    size_t end = MAX_LABEL;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80)
      --end; // not in the middle of a letter
    text.resize(end);
  }
  StringUtils::Trim(text);
  return text;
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

std::optional<Pins> ReadPins(int profile)
{
  if (profile < 0 || ActiveProfile() != profile)
    return std::nullopt;
  auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
  return Pins::Parse(skin->GetString(Setting(*skin, profile)));
}

std::optional<Config> ReadConfig(int profile)
{
  auto pins = ReadPins(profile);
  if (!pins)
    return std::nullopt;
  // Without folders there is no file to look for.
  return Config{*pins, pins->Count() ? ReadNotes() : Notes{}};
}

bool WriteConfig(int profile, const Config& before, Config after)
{
  const auto current = ReadConfig(profile);
  if (!current || current->pins.Save() != before.pins.Save() ||
      current->notes.Save() != before.notes.Save())
    return false; // The settings changed while a dialog was open.

  after.notes.Keep([&after](const std::string& url)
                   { return after.pins.Find(Key(url)) < after.pins.Count(); });
  const std::string notes = after.notes.Save();
  if (notes != before.notes.Save() && !WriteSmallFile(NOTES_FILE, notes))
  {
    Notify(Text(257), Text(66020));
    return false;
  }
  if (after.pins.Save() != before.pins.Save())
  {
    auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
    skin->SetString(Setting(*skin, profile), after.pins.Save());
  }
  return true;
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

// Reads only the enabled extensions, the current profile's favourites and its notes.
// Never execute a favourite or ask a plug-in for a listing to build this menu.
std::vector<Source> Sources(const Notes& notes)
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
    sources.push_back({Key(root.Get()), PlainText(addon->Name()), local ? icon : "", root.Get(),
                       Source::Kind::ADDON, {}, {}});
  }

  const auto addons = sources;
  const auto addonOf = [&addons](const CURL& target)
  {
    const auto it = std::ranges::find_if(addons, [&target](const Source& source)
                                         { return PluginId(source.url) == target.GetHostName(); });
    return it == addons.end() ? nullptr : &*it;
  };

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

    const auto& path = favourite.GetTarget();
    const CURL target(path);
    if (!IsFolderOf(target, path) || !Unlocked(target))
      continue;
    const auto* addon = addonOf(target);
    const auto key = Key(target.Get());
    if (!addon || std::ranges::find(sources, key, &Source::key) != sources.end())
      continue;
    sources.push_back({key, addon->label + " / " + PlainText(item->GetLabel()), addon->icon,
                       target.Get(), Source::Kind::FAVOURITE, {}, {}});
  }

  for (const auto& note : notes.All())
  {
    const auto key = Key(note.url);
    auto it = std::ranges::find(sources, key, &Source::key);
    if (it == sources.end())
    {
      const CURL target(note.url);
      if (note.kind == Note::Kind::NAME || !IsFolderOf(target, note.url) || !Unlocked(target))
        continue;
      const auto* addon = addonOf(target);
      if (!addon)
        continue;
      sources.push_back({key, addon->label, addon->icon, note.url,
                         note.kind == Note::Kind::ACTION ? Source::Kind::ACTION
                                                         : Source::Kind::FOLDER,
                         note.parent, {}});
      it = sources.end() - 1;
    }
    else if (note.kind == Note::Kind::FOLDER)
      it->kind = Source::Kind::FOLDER; // It stays when the favourite goes.
    if (!note.name.empty())
      it->label = PlainText(note.name);
    it->answer = note.answer;
  }
  std::ranges::sort(sources, {}, &Source::label);
  return sources;
}

std::vector<Placed> Arrange(const Config& config)
{
  const auto sources = Sources(config.notes);
  const auto addonName = [&sources](std::string_view url)
  {
    const auto it = std::ranges::find_if(sources, [&url](const Source& source)
                                         { return source.kind == Source::Kind::ADDON &&
                                                  PluginId(source.url) == PluginId(url); });
    return it == sources.end() ? std::string{} : it->label;
  };

  std::vector<Placed> all;
  std::vector<std::string> own;
  for (size_t i = 0; i < config.pins.Count(); ++i)
  {
    const auto& pin = config.pins[i];
    Placed placed{i, pin.where, {}, 0, {}, {}, {}, {}};
    const auto source = std::ranges::find(sources, pin.key, &Source::key);
    if (source != sources.end())
    {
      placed.source = *source;
      placed.name = source->label;
      placed.addon = addonName(source->url);
    }
    else
    {
      // The add-on is away. Its name stays, and its place in the list.
      const auto note = std::ranges::find_if(config.notes.All(), [&pin](const Note& known)
                                             { return Key(known.url) == pin.key; });
      if (note != config.notes.All().end())
      {
        placed.name = PlainText(note->name);
        placed.away = PluginId(note->url);
      }
    }
    if (const std::string start = placed.addon + " / ";
        !placed.addon.empty() && placed.name.size() > start.size() && placed.name.starts_with(start))
      placed.name.erase(0, start.size());

    if (pin.where == Where::OWN && placed.source)
    {
      const std::string id(PluginId(placed.source->url));
      if (std::ranges::find(own, id) == own.end() && own.size() < MAX_OWN)
        own.push_back(id);
      const auto at = std::ranges::find(own, id) - own.begin();
      if (at < static_cast<std::ptrdiff_t>(own.size()))
        placed.section = "own" + std::to_string(at + 1);
    }
    else if (placed.source)
      placed.section = pin.where == Where::MOVIES    ? "movies"
                       : pin.where == Where::TVSHOWS ? "tvshows"
                       : pin.where == Where::VIDEOS  ? "videos"
                                                     : "";
    all.push_back(std::move(placed));
  }

  const auto order = [](const Placed& placed)
  {
    constexpr std::string_view PLACES = "rmtvoq"; // with the first page of Home as one
    const char where = placed.where == Where::SHORTCUT ? 'r' : static_cast<char>(placed.where);
    return std::pair(PLACES.find(where), placed.section);
  };
  std::ranges::stable_sort(all, {}, order);
  std::map<std::string, size_t> counts;
  for (auto& placed : all)
    if (!placed.section.empty() && (placed.slot = ++counts[placed.section]) > MAX_ROWS)
    {
      placed.section.clear();
      placed.slot = 0;
    }
  return all;
}

bool HasRoom(const Config& config, const std::string& url, Where where)
{
  const auto index = config.pins.Find(Key(url));
  if (index == config.pins.Count() && index >= Pins::MAX_PINS)
    return false;
  if (OnFirstPage(where) || (index < config.pins.Count() && config.pins[index].where == where))
    return true;
  size_t rows = 0;
  std::vector<std::string_view> own;
  const auto all = Arrange(config);
  for (const auto& placed : all)
  {
    if (placed.where != where || !placed.source)
      continue;
    const auto addon = PluginId(placed.source->url);
    if (std::ranges::find(own, addon) == own.end())
      own.push_back(addon);
    rows += where != Where::OWN || addon == PluginId(url) ? 1 : 0;
  }
  return rows < MAX_ROWS && (where != Where::OWN || own.size() < MAX_OWN ||
                             std::ranges::find(own, PluginId(url)) != own.end());
}

std::string PlaceName(Where where, const std::string& addon)
{
  switch (where)
  {
    case Where::MOVIES:
      return Text(342);
    case Where::TVSHOWS:
      return Text(20343);
    case Where::VIDEOS:
      return Text(3);
    case Where::OWN:
      return addon;
    case Where::SEARCH:
      return Text(137);
    case Where::ROW:
    case Where::SHORTCUT:
      break;
  }
  return Text(10000);
}

void ShowSection(Where where)
{
  const char* hidden = where == Where::MOVIES    ? "HomeMenuNoMovieButton"
                       : where == Where::TVSHOWS ? "HomeMenuNoTVShowButton"
                       : where == Where::VIDEOS  ? "HomeMenuNoVideosButton"
                                                 : nullptr;
  if (!hidden)
    return;
  auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
  if (const int setting = skin->TranslateBool(hidden); skin->GetBool(setting))
    skin->SetBool(setting, false);
}

std::vector<Source> SearchSources(const Config& config)
{
  const auto sources = Sources(config.notes);
  std::vector<Source> result;
  for (size_t i = 0; i < config.pins.Count(); ++i)
  {
    if (config.pins[i].where != Where::SEARCH)
      continue;
    const auto it = std::ranges::find(sources, config.pins[i].key, &Source::key);
    if (it != sources.end() && it->kind != Source::Kind::ADDON)
      result.push_back(*it);
  }
  return result;
}

bool GoesToVideo(int nextWindow)
{
  // After a close animation, AfterRender calls Close(true) without the destination.
  // CloseWindowSync still has Window.Next set until the animation finishes.
  return nextWindow == WINDOW_VIDEO_NAV || nextWindow == WINDOW_FULLSCREEN_VIDEO ||
         (nextWindow == 0 && WindowMatches(WINDOW_NEXT, WINDOW_VIDEO_NAV));
}

int Select(int profile,
           const std::string& title,
           const std::vector<std::string>& entries,
           int focused)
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
  dialog->SetFocusedRow(focused);
  dialog->Open();
  if (!dialog->IsConfirmed() || profile != ActiveProfile())
    return -1;
  const int choice = dialog->GetSelectedItem();
  return choice >= 0 && choice < static_cast<int>(entries.size()) ? choice : -1;
}

void Notify(const std::string& title, const std::string& message)
{
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, title, message);
}

std::vector<std::string> RecentSearches(int profile)
{
  std::vector<std::string> searches;
  if (profile < 0 || profile != ActiveProfile())
    return searches;
  // An add-on can write there too: only what this could have written is taken.
  for (auto& words :
       StringUtils::Split(KODI::UTILS::ReadSmallFile(SEARCHES_FILE, MAX_SEARCHES_FILE), "\n"))
    if (!words.empty() && searches.size() < MAX_SEARCHES && PlainText(words) == words &&
        std::ranges::none_of(searches, [&words](const std::string& other)
                             { return SameWords(other, words); }))
      searches.push_back(std::move(words));
  return searches;
}

void ForgetSearches(int profile)
{
  if (profile >= 0 && profile == ActiveProfile() && !WriteSmallFile(SEARCHES_FILE, {}))
    Notify(Text(257), Text(66020));
}

void Search(int profile)
{
  const auto pins = ReadPins(profile);
  if (!pins || !pins->HasSearch())
    return;
  if (const auto config = ReadConfig(profile))
    Search(profile, SearchSources(*config));
}

void Search(int profile, std::vector<Source> sources, std::string words)
{
  if (sources.empty())
  {
    Select(profile, Text(137), {Text(10005)});
    return;
  }

  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  const int window = manager.GetActiveWindow();
  const auto opens = [](const Source& source) { return source.answer == Note::OPENS; };
  auto* page = manager.GetWindow<CGUIWindowHadesSearch>(WINDOW_HADES_SEARCH);
  if (words.empty() && !std::ranges::all_of(sources, opens))
  {
    if (page && page->ShowSearches(profile, sources))
      return;
    if (!AskWords(words))
      return;
    if (profile != ActiveProfile() || window != manager.GetActiveWindow())
      return;
  }

  KeepSearch(profile, words);

  // An add-on that was never searched shows its results in its own folder, the first time.
  const bool one = sources.size() == 1;
  if (!words.empty() && !(one && (sources[0].answer.empty() || opens(sources[0]))) && page &&
      page->Show(profile, sources, words))
    return;

  size_t choice = 0;
  if (!one)
  {
    std::vector<std::string> labels;
    for (const auto& source : sources)
      labels.push_back(source.label);
    const int selected = Select(profile, Text(137), labels);
    if (selected < 0 || window != manager.GetActiveWindow())
      return;
    choice = static_cast<size_t>(selected);
  }
  OpenSearch(profile, sources[choice], words);
}

bool AskWords(std::string& words)
{
  if (!CGUIKeyboardFactory::ShowAndGetInput(words, CVariant{Text(137)}, false))
    return false;
  StringUtils::Trim(words);
  return !words.empty();
}

void OpenSearch(int profile, const Source& source, const std::string& words)
{
  opened.reset();
  // A dialog can outlive the add-on, the permission or the choice.
  const auto config = ReadConfig(profile);
  if (!config || !std::ranges::any_of(SearchSources(*config), [&source](const Source& current)
                                      { return current.key == source.key; }))
    return;

  std::string url = source.kind == Source::Kind::ACTION ? source.parent : source.url;
  if (!words.empty() && source.answer.find(TEXT::BLANK) != std::string::npos)
    url = FillAnswer(source.answer, words);
  else if (!words.empty())
  {
    opened = std::make_unique<Opened>(
        Opened{profile, source, words, {}, Row::Clock::now() + OPEN_LIMIT});
    if (source.kind != Source::Kind::ACTION)
    {
      opened->text = std::make_shared<CScriptText>(words, TEXT_LIMIT);
      CScriptText::Offer(source.url, opened->text);
    }
  }
  CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(
      WINDOW_VIDEO_NAV, std::vector<std::string>{url, "return", "search"});
}

void Listed(const std::string& path, int items)
{
  if (!opened)
    return;
  if (Row::Clock::now() >= opened->end || opened->profile != ActiveProfile())
  {
    opened.reset();
    return;
  }

  const Source& source = opened->source;
  if (!opened->text)
  {
    // Its own folder is open, as it is when the user presses the entry there. An add-on that
    // finds another window open would show its results in some other way, or not at all.
    if (path != source.parent)
      return;
    opened->text = std::make_shared<CScriptText>(opened->words, TEXT_LIMIT);
    CScriptText::Offer(source.url, opened->text);
    if (!XFILE::CPluginDirectory::RunScriptWithParams(CURL(source.url), false))
      opened.reset();
    return;
  }

  // Only what the add-on did with the words teaches anything. They can also be lost on the way: to a
  // password that it asked for first, or as it was run again for something else.
  std::string answer;
  if (path == source.url && opened->text->NeverAsked())
  {
    answer = Note::OPENS;
    Notify(source.label, Text(66017));
  }
  else if (!opened->text->Asked())
    return;
  else if (path != source.url)
    answer = LearnAnswer(source.url, source.parent, path, opened->words);
  else if (items > 0)
    answer = Note::SAME;
  if (answer.empty())
    return; // The next folder may tell.
  const auto search = std::exchange(opened, nullptr);
  SetAnswer(*search, answer);
}

void Row::Start(CGUIBaseContainer& list,
                int window,
                const std::string& url,
                const Answer& shown,
                bool ask,
                std::optional<std::string> words)
{
  if (m_active)
    Stop(&list, window);
  m_active = true;
  m_shown = shown != nullptr;
  m_start = Clock::now();
  if (ask)
  {
    m_request = std::make_shared<CPluginRequest>();
    m_request->deadline = m_start + LIMIT;
    m_request->text = std::make_shared<CScriptText>(std::move(words), LIMIT,
                                                    CScriptText::Run::BACKGROUND);
  }
  list.SetListProvider(std::make_unique<CDirectoryProvider>(
      url, window, m_request,
      shown ? shown->items : std::vector<std::shared_ptr<const CFileItem>>{}));
}

void Row::Stop(CGUIBaseContainer* list, int window)
{
  if (m_request)
  {
    m_request->wanted = false;
    m_request->text->Leave();
    m_request.reset();
  }
  m_active = m_shown = m_taken = false;
  if (!list)
    return;
  // A label reset alone leaves the numeric cursor for the next source or profile.
  if (list->GetSelectedItem() > 0)
  {
    CGUIMessage first(GUI_MSG_ITEM_SELECT, window, list->GetID(), 0);
    list->OnMessage(first);
  }
  // Containers ignore a label reset while they still have a provider.
  list->SetListProvider(nullptr);
  CGUIMessage reset(GUI_MSG_LABEL_RESET, window, list->GetID());
  list->OnMessage(reset);
}

Row::State Row::GetState() const
{
  if (!m_active)
    return State::NONE;
  if (!m_request)
    return State::READY;
  const auto now = Clock::now();
  const auto& text = *m_request->text;
  const bool asks = text.Asked() && !text.HasText();
  switch (m_request->state.load())
  {
    case CPluginRequest::State::READY:
      return State::READY;
    case CPluginRequest::State::EMPTY:
      return asks ? State::ASKS : State::EMPTY;
    case CPluginRequest::State::LOADING:
      if (now < m_request->deadline)
        return m_shown ? State::READY : (now - m_start < SLOW ? State::LOADING : State::SLOW);
      break;
    case CPluginRequest::State::FAILED:
      break;
  }
  // The earlier answer is still there.
  return m_shown ? State::READY : (asks ? State::ASKS : State::FAILED);
}

bool Row::Loading() const
{
  return m_request && m_request->state == CPluginRequest::State::LOADING && m_request->Wanted();
}

Row::Answer Row::TakeAnswer()
{
  if (!m_request || m_taken || m_request->state != CPluginRequest::State::READY)
    return {};
  m_taken = true;
  return m_request;
}

std::string_view StateName(Row::State state)
{
  switch (state)
  {
    case Row::State::LOADING:
      return "loading";
    case Row::State::SLOW:
      return "slow";
    case Row::State::READY:
      return "ready";
    case Row::State::EMPTY:
    case Row::State::ASKS:
      return "empty";
    case Row::State::FAILED:
      return "failed";
    case Row::State::NONE:
      break;
  }
  return "";
}

std::string StateText(Row::State state)
{
  switch (state)
  {
    case Row::State::SLOW:
      return Text(66009);
    case Row::State::EMPTY:
      return Text(66011);
    case Row::State::ASKS:
      return Text(66018);
    case Row::State::FAILED:
      return Text(66010);
    default:
      return {};
  }
}

Watch::Watch(const Source& source) : m_favourite(source.kind == Source::Kind::FAVOURITE)
{
  // MetadataChanged only tells when an add-on was last used: every visit to it sends one.
  CServiceBroker::GetAddonMgr().Events().Subscribe(
      this, [this, id = CURL(source.url).GetHostName()](const ADDON::AddonEvent& event)
      {
        if (id == event.addonId && (typeid(event) == typeid(ADDON::AddonEvents::Disabled) ||
                                    typeid(event) == typeid(ADDON::AddonEvents::ReInstalled) ||
                                    typeid(event) == typeid(ADDON::AddonEvents::UnInstalled)))
          m_changed = true;
      });
  if (m_favourite)
    CServiceBroker::GetFavouritesService().Events().Subscribe(
        this, [this](const CFavouritesService::FavouritesUpdated&) { m_changed = true; });
}

Watch::Watch(std::set<std::string, std::less<>> away) : m_favourite(false)
{
  CServiceBroker::GetAddonMgr().Events().Subscribe(
      this, [this, ids = std::move(away)](const ADDON::AddonEvent& event)
      {
        if (ids.contains(event.addonId) && (typeid(event) == typeid(ADDON::AddonEvents::Enabled) ||
                                            typeid(event) == typeid(ADDON::AddonEvents::ReInstalled)))
          m_changed = true;
      });
}

Watch::~Watch()
{
  if (m_favourite)
    CServiceBroker::GetFavouritesService().Events().Unsubscribe(this);
  CServiceBroker::GetAddonMgr().Events().Unsubscribe(this);
}
} // namespace KODI::HOME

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
  // What an add-on answered is only for the profile that asked, and not while it is locked.
  if (m_sourceProfile < 0 || m_sourceProfile != m_answersProfile)
    m_answers.clear();
  m_answersProfile = m_sourceProfile;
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
    m_row.Stop(dynamic_cast<CGUIBaseContainer*>(GetControl(ID_ROW)), GetID());
    m_sourceWatch.reset();
    SetProperty("Hades.Home.Index", "");
    SetProperty("Hades.Home.Type", "");
    SetProperty("Hades.Home.Label", "");
    SetProperty("Hades.Home.Icon", "");
    SetProperty("Hades.Home.State", "");
    SetProperty("Hades.Home.Message", "");
    m_rowState = Row::State::NONE;
    m_sourcePosition = 0;
    m_sourceKey.clear();
  }
}

void CGUIWindowHome::ClearSources(int nextWindowID)
{
  m_sourceReturn.reset();
  if (m_sourceWatch && GoesToVideo(nextWindowID) && CurrentSource())
  {
    const int id = GetFocusedControlID();
    if (id == ID_ROW || id == ID_SOURCE)
    {
      const bool row = GetProperty("Hades.Home.Type").asString() == "row";
      SourceReturn back{m_sourceProfile,
                        nextWindowID == WINDOW_FULLSCREEN_VIDEO ? nextWindowID : WINDOW_VIDEO_NAV,
                        row, m_sourceKey, {}};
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

void CGUIWindowHome::ShowSource(size_t position, bool focus, const SourceReturn* back, bool ask)
{
  DetachSource();
  const auto pins = ReadFirstPage(m_sourceProfile);
  const size_t count = pins ? pins->Count() : 0;
  SetProperty("Hades.Home.Count", count ? std::to_string(count) : "");
  SetProperty("Hades.Home.Search", pins && pins->HasSearch() ? "1" : "");
  m_sourceFocus = focus ? 3 : 0;
  if (back)
  {
    const size_t index = pins ? pins->Find(back->source) : count;
    if (index == count || ((*pins)[index].where == Where::ROW) != back->row)
      return;
    position = index + 1;
  }
  if (!position || position > count)
    return;

  m_sourcePosition = position;
  m_sourceKey = (*pins)[position - 1].key;
  SetProperty("Hades.Home.Index", std::to_string(position));
  const auto config = ReadConfig(m_sourceProfile);
  const auto sources = Sources(config ? config->notes : Notes{});
  auto source = std::ranges::find(sources, m_sourceKey, &Source::key);
  if (source == sources.end())
  {
    if (back)
      DetachSource();
    else
      SetProperty("Hades.Home.Label", Text(10005));
    return;
  }

  m_sourceWatch = std::make_unique<Watch>(*source);
  const bool row = (*pins)[position - 1].where == Where::ROW;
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
    {
      // The last answer is there at once. The add-on is asked again behind it when that is not
      // recent, or after a trip into its folders or the player, which can change its marks.
      const auto answer = m_answers.find(m_sourceKey);
      const bool known = answer != m_answers.end();
      const bool fresh = known && !back && !ask && Row::Clock::now() - answer->second.time < FRESH;
      m_row.Start(*list, GetID(), source->url, known ? answer->second.items : nullptr, !fresh);
      UpdateRow();
    }
  }
}

void CGUIWindowHome::UpdateRow()
{
  const auto state = m_row.GetState();
  if (auto answer = m_row.TakeAnswer())
    m_answers.insert_or_assign(m_sourceKey, Answer{std::move(answer), Row::Clock::now()});
  else if (state == Row::State::EMPTY || state == Row::State::ASKS)
    m_answers.erase(m_sourceKey);
  if (state == m_rowState)
    return;
  m_rowState = state;
  SetProperty("Hades.Home.State", std::string(StateName(state)));
  SetProperty("Hades.Home.Message", StateText(state));
}

void CGUIWindowHome::SourcesChanged()
{
  if (!IsActive() || m_sourceProfile < 0)
    return;
  m_shelves.Load(m_sourceProfile);
  const auto pins = ReadFirstPage(m_sourceProfile);
  const size_t position = pins ? pins->Find(m_sourceKey) + 1 : 0;
  if (!m_sourcePosition || !pins || position > pins->Count())
    ShowSource(0, m_sourcePosition != 0);
  else
  {
    // What is on screen stays as it is, wherever it is now.
    m_sourcePosition = position;
    SetProperty("Hades.Home.Index", std::to_string(position));
    SetProperty("Hades.Home.Count", std::to_string(pins->Count()));
    SetProperty("Hades.Home.Search", pins->HasSearch() ? "1" : "");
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
  // The skin enables the row on the next visibility pass. An earlier answer is there already.
  if (list->GetCondition(CONTAINER_ISUPDATING, 0) && !list->GetListItem(0))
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
  if (m_shelves.KeepFocus(previousControl))
    return true;
  return m_sourcePosition &&
         (m_sourceFocus || (previousControl == ID_ROW && GetFirstFocusableControl(ID_SOURCE)));
}

void CGUIWindowHome::FrameMove()
{
  m_shelves.Update();
  if (m_shelves.NeedsPlaces())
  {
    // A row more than the skin file has places for, put on Home from Home itself: it is loaded again.
    CGUIMessage leave(GUI_MSG_WINDOW_DEINIT, 0, 0, GetID());
    OnMessage(leave);
    CGUIMessage enter(GUI_MSG_WINDOW_INIT, 0, 0, GetID());
    OnMessage(enter);
  }
  if (m_sourcePosition && !CurrentSource())
  {
    m_answers.erase(m_sourceKey);
    ShowSource(0, true);
  }
  if (m_sourcePosition)
    UpdateRow();
  if (!m_restoreItem.empty())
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
  if (!CServiceBroker::GetAppMessenger()->IsProcessThread())
    return;
  const int profile = ActiveProfile();
  if (profile < 0)
    return;
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  const int window = manager.GetActiveWindow();
  const bool edits = operation == "edit" || operation == "add";
  if (window != WINDOW_HOME && !(edits && window == WINDOW_SKIN_SETTINGS))
    return;
  if (window == WINDOW_HOME && profile != m_sourceProfile)
    return;

  m_restoreItem.clear();
  const auto pins = ReadFirstPage(profile);
  if (!pins)
    return;
  if (operation == "edit" || operation == "add")
  {
    if (g_passwordManager.CheckMenuLock(WINDOW_SETTINGS_MENU))
      if (auto* page = manager.GetWindow<CGUIWindowHadesRows>(WINDOW_HADES_ROWS))
        page->Show(profile, operation == "add", m_shelves.FocusedKey());
    return;
  }

  if (operation == "search")
  {
    Search(profile);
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
  if (operation == "retry")
  {
    if (m_sourcePosition)
      ShowSource(m_sourcePosition, false, nullptr, true);
    return;
  }
  if (operation == "open" && CurrentSource() && m_sourcePosition &&
      m_sourcePosition <= pins->Count() && (*pins)[m_sourcePosition - 1].key == m_sourceKey)
  {
    const auto config = ReadConfig(profile);
    const auto sources = Sources(config ? config->notes : Notes{});
    const auto source = std::ranges::find(sources, m_sourceKey, &Source::key);
    if (source == sources.end() || !CurrentSource())
      return;
    if ((*pins)[m_sourcePosition - 1].where == Where::SEARCH && source->kind != Source::Kind::ADDON)
      Search(profile, {*source});
    else if (source->kind != Source::Kind::ACTION)
      manager.ActivateWindow(WINDOW_VIDEO_NAV, std::vector<std::string>{source->url, "return"});
  }
}
