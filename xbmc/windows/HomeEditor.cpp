/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "FileItem.h"
#include "FileItemList.h"
#include "GUIPassword.h"
#include "GUIWindowHome.h"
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
#include <chrono>
#include <utility>

using namespace std::chrono_literals;

namespace KODI::HOME
{
namespace
{
constexpr auto BROWSE_LIMIT = 30s;
constexpr unsigned int BUSY_DELAY = 200;

std::string View(const Pin& pin)
{
  return Text(pin.search ? 137 : (pin.row ? 66007 : 66008));
}

// Home and the search share their places. A folder that has one can change to the other.
bool HasRoom(const Pins& pins, const std::string& url)
{
  return pins.Count() < Pins::MAX_PINS || pins.Find(Key(url)) < pins.Count();
}

std::string NoRoom()
{
  return StringUtils::Format(Text(66631), Pins::MAX_PINS);
}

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

// A folder that asks what to search has no titles for a row, and only listing it tells. One that
// does not answer now can do it later, so that alone is no reason against it.
bool CanBeRow(int profile, const std::string& url, const std::string& label)
{
  const auto listing = List(url);
  if (!listing || profile != ActiveProfile())
    return false;
  if (!listing->request->text->Asked())
    return true;
  Select(profile, label, {Text(66018)});
  return false;
}

// An entry that runs the add-on without a folder, such as "New search". A title to play can look
// like one, but it says what it is.
bool IsAction(const CFileItem& item)
{
  return !item.IsFolder() && item.IsPlugin() && !item.GetProperty("isplayable").asBoolean() &&
         (!item.HasVideoInfoTag() || (item.GetVideoInfoTag()->m_type.empty() &&
                                      item.GetVideoInfoTag()->GetDuration() == 0));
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

// The note of a folder that was chosen. An add-on's first folder needs none.
Note MakeNote(const std::string& url,
              const std::string& parent,
              const std::string& label,
              const std::vector<Source>& addons)
{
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

/*!
 \brief Walk through the folders of an add-on to choose one.
 \param search whether to look for the entry that asks what to search, which ends the walk: a folder
        is known by listing it, and an entry that opens none is never run here, only offered
 */
std::optional<Note> Browse(int profile, const Folder& first, bool search)
{
  const auto addons = Sources({});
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
    const bool asks = listing && listing->request->text->Asked();
    const bool failed = listing && !asks && !listing->listed;
    if (asks && search)
      return MakeNote(folder.url, {}, folder.label, addons);
    if (failed)
      labels.push_back(Text(66015));
    else if (listing && !asks)
    {
      labels.push_back(Text(66004));
      for (const auto& item : listing->items)
      {
        const std::string url = Address(item->GetPath());
        const bool action = search && IsAction(*item) && PluginId(url) == PluginId(folder.url);
        const auto label = PlainText(item->GetLabel());
        if (url.empty() || label.empty() || (!item->IsFolder() && !action))
          continue;
        labels.push_back(label);
        folders.push_back({url, label, {}});
        actions.push_back(action);
      }
    }

    int choice = -1;
    if (asks)
      Select(profile, folder.label, {Text(66018)}); // It has no list of its own to put on Home.
    else if (listing)
      choice = Select(profile, failed ? Text(66010) : (search ? Text(66019) : folder.label), labels);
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
      return MakeNote(folder.url, {}, folder.label, addons);
    const auto& chosen = folders[choice - 1];
    if (actions[choice - 1])
      return MakeNote(chosen.url, folder.url, chosen.label, addons);
    path.push_back(chosen);
  }
}

// Put a folder in its place, also when it already has another one.
bool Put(Config& config, const Note& note, bool row, bool search)
{
  const auto key = Key(note.url);
  const auto index = config.pins.Find(key);
  if (index < config.pins.Count())
    config.pins.Change(index, search ? Pins::Edit::SEARCH
                                     : (row ? Pins::Edit::ROW : Pins::Edit::SHORTCUT));
  else if (!config.pins.Add({key, row, search}))
    return false;
  if (note.kind != Note::Kind::NAME && !config.notes.Set(note))
    return false;
  // A dialog can outlive a favourite, a permission or an add-on.
  return FindSource(Sources(config.notes), note.url) != nullptr;
}

std::optional<Edited> AddFolder(int profile, const Config& saved, bool search)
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
  const int origin = Select(profile, Text(1037) + " / " + Text(1036), labels);
  if (origin < 0)
    return std::nullopt;

  const auto& source = origins[origin];
  Note note{Note::Kind::NAME, source.url, {}, {}, {}};
  if (source.kind == Source::Kind::ADDON)
  {
    const auto chosen = Browse(profile, {source.url, source.label, {}}, search);
    if (!chosen)
      return std::nullopt;
    note = *chosen;
  }
  if (search && note.kind == Note::Kind::NAME && source.kind == Source::Kind::ADDON)
  {
    // The first folder of an add-on cannot be a search by itself, so note it as a folder.
    note.kind = Note::Kind::FOLDER;
    note.name = source.label;
  }

  int row = 0;
  if (!search)
  {
    row = Select(profile, note.name.empty() ? source.label : note.name,
                 {Text(66007), Text(66008)});
    // The walk through an add-on listed the folder already.
    if (row < 0 || (row == 0 && source.kind == Source::Kind::FAVOURITE &&
                    !CanBeRow(profile, source.url, source.label)))
      return std::nullopt;
  }
  auto config = saved;
  if (!Put(config, note, !search && row == 0, search))
    return std::nullopt;
  const size_t position = config.pins.Find(Key(note.url)) + 1;
  return Edited{std::move(config), position};
}

bool Full(int profile, const Config& saved)
{
  if (saved.pins.Count() < Pins::MAX_PINS)
    return false;
  Select(profile, Text(15019), {NoRoom()});
  return true;
}

std::optional<Config> Rename(const Config& saved, const Source& source)
{
  std::string name = source.label;
  if (!CGUIKeyboardFactory::ShowAndGetInput(name, CVariant{Text(118)}, true))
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

int TargetWindow()
{
  return CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow();
}
} // namespace

std::optional<Edited> Add(int profile, const Config& saved)
{
  return Full(profile, saved) ? std::nullopt : AddFolder(profile, saved, false);
}

std::optional<Edited> Edit(int profile, const Config& saved, size_t position)
{
  const auto& pins = saved.pins;
  const auto sources = Sources(saved.notes);
  std::vector<std::string> entries;
  for (size_t i = 0; i < pins.Count(); ++i)
  {
    auto it = std::ranges::find(sources, pins[i].key, &Source::key);
    entries.push_back((it == sources.end() ? Text(10005) : it->label) + " / " + View(pins[i]));
  }
  if (!sources.empty())
    entries.push_back(Text(15019));

  if (entries.empty())
  {
    Select(profile, Text(1037), {Text(284)});
    return std::nullopt;
  }

  const int selected = Select(profile, Text(31040), entries, position > 0 ? position - 1 : 0);
  if (selected < 0)
    return std::nullopt;
  const auto index = static_cast<size_t>(selected);
  if (index == pins.Count())
  {
    if (Full(profile, saved))
      return std::nullopt;
    const int place = Select(profile, Text(15019), {Text(66005), Text(66006)});
    auto added = place < 0 ? std::nullopt : AddFolder(profile, saved, place == 1);
    if (added)
      added->next.reset();
    return added;
  }

  constexpr int RENAME = -1;
  std::vector<int> edits;
  std::vector<std::string> labels;
  const auto add = [&edits, &labels](int label, auto edit)
  {
    labels.push_back(Text(label));
    edits.push_back(static_cast<int>(edit));
  };
  const auto source = std::ranges::find(sources, pins[index].key, &Source::key);
  if (source != sources.end())
  {
    const bool action = source->kind == Source::Kind::ACTION;
    if (!pins[index].row && !action)
      add(66007, Pins::Edit::ROW);
    if ((pins[index].row || pins[index].search) && !action)
      add(66008, Pins::Edit::SHORTCUT);
    if (source->kind != Source::Kind::ADDON && !pins[index].search)
      add(66002, Pins::Edit::SEARCH);
    add(118, RENAME);
  }
  if (index > 0)
    add(13332, Pins::Edit::UP);
  if (index + 1 < pins.Count())
    add(13333, Pins::Edit::DOWN);
  add(1210, Pins::Edit::REMOVE);
  const int choice = Select(profile, entries[index], labels);
  if (choice < 0)
    return std::nullopt;

  if (edits[choice] == RENAME)
  {
    auto config = Rename(saved, *source);
    if (!config || profile != ActiveProfile())
      return std::nullopt;
    return Edited{std::move(*config), index + 1};
  }
  const auto edit = static_cast<Pins::Edit>(edits[choice]);
  if (edit == Pins::Edit::ROW && !CanBeRow(profile, source->url, source->label))
    return std::nullopt;
  Edited result{saved, std::nullopt};
  if (!result.config.pins.Change(index, edit))
    return std::nullopt;
  if (edit == Pins::Edit::UP || edit == Pins::Edit::DOWN)
    result.next = edit == Pins::Edit::UP ? index : index + 2;
  else if (edit != Pins::Edit::REMOVE)
  {
    // A modal dialog can outlive a favourite, permission or plug-in. Missing
    // entries can still be removed and reordered, but cannot be enabled.
    const auto current = Sources(saved.notes);
    const auto it = std::ranges::find(current, source->key, &Source::key);
    if (it == current.end() || it->kind != source->kind)
      return std::nullopt;
  }
  return result;
}

bool IsPlaced(const CFileItem& item, Place place)
{
  const std::string url = Address(item.GetPath());
  const auto pins = url.empty() ? std::nullopt : ReadPins(ActiveProfile());
  const size_t index = pins ? pins->Find(Key(url)) : 0;
  return pins && index < pins->Count() && (*pins)[index].search == (place == Place::SEARCH);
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
  std::string name;
  int done = 0;
  if (placed)
  {
    config.pins.Change(config.pins.Find(Key(url)), Pins::Edit::REMOVE);
    name = label;
    done = 66012;
  }
  else
  {
    std::optional<Note> note;
    int row = -1;
    // (what the walk through an add-on chooses is another folder: see below)
    if ((place == Place::HOME || IsAction(item)) && !HasRoom(config.pins, url))
    {
      Notify(label, NoRoom());
      return;
    }
    if (place == Place::HOME)
    {
      note = MakeNote(url, {}, label, Sources({}));
      const auto title = note->name.empty() ? label : note->name;
      row = Select(profile, title, {Text(66007), Text(66008)});
      if (row < 0 || (row == 0 && !CanBeRow(profile, url, title)))
        return;
    }
    else if (IsAction(item))
      note = MakeNote(url, Address(folder), label, Sources({}));
    else
      note = Browse(profile, {url, label, {}}, true);
    if (!note || window != TargetWindow())
      return;
    if (place == Place::SEARCH && note->kind == Note::Kind::NAME)
    {
      note->kind = Note::Kind::FOLDER;
      note->name = label;
    }
    const bool room = HasRoom(config.pins, note->url);
    if (!Put(config, *note, row == 0, place == Place::SEARCH))
    {
      Notify(label, room ? Text(66020) : NoRoom());
      return;
    }
    name = note->name.empty() ? label : note->name;
    done = place == Place::HOME ? 66021 : 66022;
  }
  if (!WriteConfig(profile, *saved, std::move(config)))
    return;
  Notify(name, Text(done));
  if (auto* home = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIWindowHome>(
          WINDOW_HOME))
    home->SourcesChanged();
}
} // namespace KODI::HOME
