/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "FileItem.h"
#include "FileItemList.h"
#include "GUIPassword.h"
#include "GUIWindowHome.h"
#include "HomeShelves.h"
#include "HomeSources.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "dialogs/GUIDialogBusy.h"
#include "filesystem/PluginDirectory.h"
#include "filesystem/PluginRequest.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIKeyboardFactory.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "interfaces/generic/ScriptText.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "video/VideoInfoTag.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <utility>

using namespace std::chrono_literals;

namespace KODI::HOME
{
namespace
{
constexpr auto BROWSE_LIMIT = 30s;
constexpr auto LOOK_LIMIT = 10s;
constexpr unsigned int BUSY_DELAY = 200;

struct Listing
{
  std::shared_ptr<CPluginRequest> request = std::make_shared<CPluginRequest>();
  CFileItemList items;
  std::atomic_bool listed{false};
};

struct Folder
{
  std::string url;
  std::string label;
  std::shared_ptr<Listing> listing; //!< kept for the way back
};

// List a folder of an add-on while the interface goes on. None where the user stopped it.
// Nothing is typed for the user here: an add-on that asks for text only shows that it does.
std::shared_ptr<Listing> List(const std::string& url)
{
  auto listing = std::make_shared<Listing>();
  auto& request = *listing->request;
  request.deadline = CPluginRequest::Clock::now() + BROWSE_LIMIT;
  request.text = std::make_shared<CScriptText>(std::nullopt, BROWSE_LIMIT);
  if (!CGUIDialogBusy::WaitDetached(
          [listing, url](const std::atomic<bool>&)
          {
            XFILE::CPluginDirectory directory(listing->request);
            listing->listed = directory.GetDirectory(CURL(url), listing->items);
          },
          BUSY_DELAY, true))
  {
    request.wanted = false;
    request.text->Leave();
    return {};
  }
  return listing;
}

/*!
 \brief List a folder as its row will do it, and wait for it a little with the busy sign.
 Nothing of the add-on comes up meanwhile. None where the user stopped it. One that takes longer still
 can be put on Home: only the section that is proposed is not known.
 */
std::unique_ptr<const Asked> LookInto(const std::string& url)
{
  auto asked = std::make_unique<const Asked>(url);
  if (!CGUIDialogBusy::WaitDetached(
          [waits = asked->Waits(),
           end = std::chrono::steady_clock::now() + LOOK_LIMIT](const std::atomic<bool>& abandoned)
          {
            while (!abandoned && waits() && std::chrono::steady_clock::now() < end)
              std::this_thread::sleep_for(20ms);
          },
          BUSY_DELAY, true))
    return {};
  return asked;
}

std::string Address(const std::string& path)
{
  const std::string url = CURL(path).Get();
  return PluginId(url).empty() ? std::string{} : url;
}

const Source* FindSource(const std::vector<Source>& sources, const std::string& url)
{
  const auto it = std::ranges::find(sources, Key(url), &Source::key);
  return it == sources.end() ? nullptr : &*it;
}

/*!
 \brief Walk through the folders of an add-on to the entry that asks what to search, which ends the walk.
 A folder is known by listing it, and an entry that opens none is never run here, only offered.
 */
std::optional<Note> Browse(int profile, const Folder& first)
{
  std::vector<Folder> path{first};
  while (true)
  {
    if (!path.back().listing)
      path.back().listing = List(path.back().url);
    const Folder folder = path.back();
    const auto& listing = folder.listing;
    if (profile != ActiveProfile())
      return std::nullopt;

    std::vector<std::string> labels;
    std::vector<Folder> folders;
    std::vector<bool> actions;
    if (listing && listing->request->text->Asked())
      return MakeNote(folder.url, {}, folder.label);
    const bool failed = listing && !listing->listed;
    if (failed)
      labels.push_back(Text(66015));
    else if (listing)
    {
      labels.push_back(Text(66004));
      for (const auto& item : listing->items)
      {
        const std::string url = Address(item->GetPath());
        const bool action = IsAction(*item) && PluginId(url) == PluginId(folder.url);
        const auto label = PlainText(item->GetLabel());
        if (url.empty() || label.empty() || (!item->IsFolder() && !action))
          continue;
        labels.push_back(label);
        folders.push_back({url, label, {}});
        actions.push_back(action);
      }
    }

    int choice = -1;
    if (listing)
      choice = Select(profile, Text(failed ? 66010 : 66019), labels);
    if (profile != ActiveProfile())
      return std::nullopt;
    if (choice < 0)
    {
      path.pop_back();
      if (path.empty())
        return std::nullopt;
      continue;
    }
    if (failed)
    {
      path.back().listing.reset();
      continue;
    }
    if (choice == 0)
      return MakeNote(folder.url, {}, folder.label);
    const auto& chosen = folders[choice - 1];
    if (actions[choice - 1])
      return MakeNote(chosen.url, folder.url, chosen.label);
    path.push_back(chosen);
  }
}

int TargetWindow()
{
  return CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow();
}
} // namespace

// An entry that runs the add-on without a folder, such as "New search". A title to play can look
// like one, but it says what it is.
bool IsAction(const CFileItem& item)
{
  return !item.IsFolder() && item.IsPlugin() && !item.GetProperty("isplayable").asBoolean() &&
         (!item.HasVideoInfoTag() || (item.GetVideoInfoTag()->m_type.empty() &&
                                      item.GetVideoInfoTag()->GetDuration() == 0));
}

// An add-on's first folder needs no note.
Note MakeNote(const std::string& url, const std::string& parent, const std::string& label)
{
  const auto addons = Sources({});
  const auto* own = FindSource(addons, url);
  if (own && own->kind == Source::Kind::ADDON)
    return {Note::Kind::NAME, url, {}, {}, {}};
  const auto addon = std::ranges::find_if(addons, [&url](const Source& source)
                                          { return source.kind == Source::Kind::ADDON &&
                                                   PluginId(source.url) == PluginId(url); });
  std::string name = addon == addons.end() ? std::string{} : addon->label;
  const auto plain = PlainText(label);
  if (!plain.empty() && plain != name)
    name += " / " + plain;
  return {parent.empty() ? Note::Kind::FOLDER : Note::Kind::ACTION, url, parent, PlainText(name),
          {}};
}

bool Put(Config& config, const Note& note, Where where)
{
  if (!HasRoom(config, note.url, where))
    return false;
  const auto key = Key(note.url);
  const auto index = config.pins.Find(key);
  if (index < config.pins.Count() ? !config.pins.Put(index, where) : !config.pins.Add({key, where}))
    return false;
  // A name that the user gave stays.
  const auto* known = config.notes.Find(note.url);
  if (note.kind != Note::Kind::NAME && (!known || known->kind != note.kind) &&
      !config.notes.Set(note))
    return false;
  // A dialog can outlive a favourite, a permission or an add-on.
  return FindSource(Sources(config.notes), note.url) != nullptr;
}

void NotifyNoRoom(const std::string& title)
{
  Notify(title, Text(65969));
}

std::optional<Where> AskPlace(int profile,
                              const Config& config,
                              const std::string& title,
                              const std::string& url,
                              Where proposed,
                              bool list)
{
  const auto addons = Sources({});
  const auto addon = std::ranges::find_if(
      addons, [&url](const Source& source) { return PluginId(source.url) == PluginId(url); });
  const auto index = config.pins.Find(Key(url));
  std::vector<Where> places;
  std::vector<std::string> labels;
  int focused = 0;
  for (const auto where : {Where::MOVIES, Where::TVSHOWS, Where::VIDEOS, Where::OWN, Where::ROW,
                           Where::SEARCH, Where::SHORTCUT})
  {
    if ((index < config.pins.Count() && config.pins[index].where == where) ||
        !HasRoom(config, url, where) || (where == Where::OWN && addon == addons.end()) ||
        (where != Where::SHORTCUT && list == (where == Where::SEARCH)))
      continue;
    if (where == proposed)
      focused = static_cast<int>(places.size());
    places.push_back(where);
    labels.push_back(where == Where::SEARCH ? Text(66002)
                     : where == Where::OWN
                         ? StringUtils::Format(Text(65964), PlaceName(where, addon->label))
                     : OnFirstPage(where)
                         ? PlaceName(where, {}) + " · " + Text(where == Where::ROW ? 66007 : 66008)
                         : PlaceName(where, {}));
  }
  if (places.empty())
  {
    NotifyNoRoom(title);
    return std::nullopt;
  }
  const int choice = Select(profile, title, labels, focused);
  return choice < 0 ? std::nullopt : std::make_optional(places[choice]);
}

Where PlaceFor(Content content)
{
  return content == Content::MOVIES                                    ? Where::MOVIES
         : content == Content::TVSHOWS || content == Content::EPISODES ? Where::TVSHOWS
                                                                       : Where::VIDEOS;
}

std::optional<Config> AddSearch(int profile, const Config& saved)
{
  // The add-ons, and the folders that already are favourites.
  std::vector<Source> origins;
  std::vector<std::string> labels;
  for (const auto& source : Sources({}))
    if (source.kind == Source::Kind::ADDON || (source.kind == Source::Kind::FAVOURITE &&
                                               saved.pins.Find(source.key) == saved.pins.Count()))
    {
      origins.push_back(source);
      labels.push_back(source.label);
    }
  if (origins.empty())
  {
    Select(profile, Text(1037), {Text(284)});
    return std::nullopt;
  }
  const int origin = Select(profile, Text(66006), labels);
  if (origin < 0)
    return std::nullopt;

  const auto& source = origins[origin];
  Note note{Note::Kind::NAME, source.url, {}, {}, {}};
  if (source.kind == Source::Kind::ADDON)
  {
    const auto chosen = Browse(profile, {source.url, source.label, {}});
    if (!chosen)
      return std::nullopt;
    note = *chosen;
    if (note.kind == Note::Kind::NAME)
    {
      // The first folder of an add-on cannot be a search by itself, so note it as a folder.
      note.kind = Note::Kind::FOLDER;
      note.name = source.label;
    }
  }
  auto config = saved;
  if (!Put(config, note, Where::SEARCH))
  {
    NotifyNoRoom(source.label);
    return std::nullopt;
  }
  return config;
}

std::optional<Config> Rename(const Config& saved, const Source& source, const std::string& shown)
{
  std::string name = shown;
  if (!CGUIKeyboardFactory::ShowAndGetInput(name, CVariant{Text(118)}, true) || name == shown)
    return std::nullopt;
  name = PlainText(name);

  auto config = saved;
  const auto* known = config.notes.Find(source.url);
  Note note = known ? *known : Note{Note::Kind::NAME, source.url, {}, {}, {}};
  if (name.empty() && note.kind != Note::Kind::NAME)
    return std::nullopt; // It has no other name.
  note.name = name;
  if (!config.notes.Set(std::move(note)))
    return std::nullopt;
  return config;
}

bool IsPlaced(const CFileItem& item, Place place)
{
  const std::string url = Address(item.GetPath());
  const auto pins = url.empty() ? std::nullopt : ReadPins(ActiveProfile());
  const size_t index = pins ? pins->Find(Key(url)) : 0;
  return pins && index < pins->Count() &&
         ((*pins)[index].where == Where::SEARCH) == (place == Place::SEARCH);
}

bool CanPlace(const CFileItem& item, const std::string& folder, Place place)
{
  const std::string url = Address(item.GetPath());
  if (url.empty() || item.IsParentFolder() || ActiveProfile() < 0)
    return false;
  const bool action = place == Place::SEARCH && IsAction(item) &&
                      PluginId(url) == PluginId(Address(folder));
  if (!item.IsFolder() && !action)
    return false;
  // Only the add-ons that Home can show, by their folder and its lock.
  const Note note{action ? Note::Kind::ACTION : Note::Kind::FOLDER, url,
                  action ? Address(folder) : std::string{}, {}, {}};
  Notes notes;
  return notes.Set(note) && FindSource(Sources(notes), url);
}

void TogglePlace(const CFileItem& item, const std::string& folder, Place place)
{
  const int profile = ActiveProfile();
  const auto saved = ReadConfig(profile);
  const bool placed = IsPlaced(item, place);
  if (!saved || (!placed && !CanPlace(item, folder, place)) ||
      !g_passwordManager.CheckMenuLock(WINDOW_SETTINGS_MENU))
    return;

  const int window = TargetWindow();
  const std::string url = Address(item.GetPath());
  const auto label = PlainText(item.GetLabel());
  auto config = *saved;
  std::string name = label;
  int done = 66012;
  if (placed)
    config.pins.Remove(config.pins.Find(Key(url)));
  else
  {
    std::optional<Note> note;
    Where where = Where::SEARCH;
    // What the walk through an add-on ends in is another folder, and has its own check below.
    if ((place == Place::HOME || IsAction(item)) && !HasRoom(config, url, Where::SEARCH))
    {
      NotifyNoRoom(label);
      return;
    }
    if (place == Place::HOME)
    {
      note = MakeNote(url, {}, label);
      const auto title = note->name.empty() ? label : note->name;
      const auto asked = LookInto(url);
      if (!asked || window != TargetWindow())
        return;
      const auto state = asked->GetState();
      const auto titles = asked->GetTitles();
      const auto chosen = AskPlace(profile, config, title, url, PlaceFor(titles.content),
                                   state != Asked::State::WORDS);
      if (!chosen)
        return;
      where = *chosen;
      if (state == Asked::State::READY)
        KeepTitles(url, titles);
    }
    else if (IsAction(item))
      note = MakeNote(url, Address(folder), label);
    else
      note = Browse(profile, {url, label, {}});
    if (!note || window != TargetWindow())
      return;
    if (place == Place::SEARCH && note->kind == Note::Kind::NAME)
    {
      note->kind = Note::Kind::FOLDER;
      note->name = label;
    }
    const bool room = HasRoom(config, note->url, where);
    if (!Put(config, *note, where))
    {
      if (room)
        Notify(label, Text(66020));
      else
        NotifyNoRoom(label);
      return;
    }
    if (!note->name.empty())
      name = note->name;
    done = where == Where::SEARCH ? 66022 : 66021;
    ShowSection(where);
  }
  if (!WriteConfig(profile, *saved, std::move(config)))
    return;
  Notify(name, Text(done));
  if (auto* home = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIWindowHome>(
          WINDOW_HOME))
    home->SourcesChanged();
}
} // namespace KODI::HOME
