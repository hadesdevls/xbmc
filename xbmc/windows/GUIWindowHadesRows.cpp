/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "GUIWindowHadesRows.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "GUIWindowHome.h"
#include "ServiceBroker.h"
#include "addons/Skin.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"

#include <algorithm>
#include <array>
#include <functional>
#include <utility>

using namespace KODI::HOME;

namespace
{
constexpr const char* SKIN_FILE = "HadesRows.xml";
constexpr int ID_LIST = 28300;
constexpr int ID_BUTTON = 28301;
constexpr int ID_OTHER = 28302;

constexpr int MAX_DEPTH = 3; // that the skin can tell apart

std::string ContentName(Content content)
{
  switch (content)
  {
    case Content::MOVIES:
      return Text(342);
    case Content::TVSHOWS:
      return Text(20343);
    case Content::EPISODES:
      return Text(20360);
    case Content::MIXED:
    case Content::UNKNOWN:
      return Text(10024);
    case Content::FOLDERS:
    case Content::NOTHING:
      break;
  }
  return {};
}
} // namespace

CGUIWindowHadesRows::CGUIWindowHadesRows() : CGUIWindow(WINDOW_HADES_ROWS, SKIN_FILE)
{
  m_loadType = KEEP_IN_MEMORY;
}

CGUIWindowHadesRows::~CGUIWindowHadesRows() = default;

void CGUIWindowHadesRows::Show(int profile, bool add, const std::string& key)
{
  auto* gui = CServiceBroker::GetGUI();
  const auto skin = gui->GetSkinInfo();
  const auto config = ReadConfig(profile);
  if (!config || !skin || !skin->HasSkinFile(SKIN_FILE) || IsActive())
    return;
  Clear();
  m_profile = profile;
  m_page = add || !config->pins.Count() ? Page::ADDONS : Page::ROWS;
  m_key = key;
  gui->GetWindowManager().ActivateWindow(WINDOW_HADES_ROWS);
}

void CGUIWindowHadesRows::Clear()
{
  m_lines.clear();
  m_root.reset();
  m_rows.clear();
  m_addons.clear();
  m_config = {};
  m_key.clear();
  m_moving = m_filled = false;
  m_toButton = 0;
  m_profile = -1;
}

void CGUIWindowHadesRows::OnInitWindow()
{
  m_leaving = false;
  if (m_profile >= 0)
  {
    // Back from the add-on that wanted something: it is asked again when the user says so.
    if (m_root)
    {
      const std::function<void(Folder&)> forget = [&forget](Folder& folder)
      {
        if (folder.state == Asked::State::CALLS)
          folder.state.reset();
        for (const auto& child : folder.children)
          forget(*child);
      };
      forget(*m_root);
      if (!m_root->state)
        m_root->queued = true;
    }
    Fill();
  }
  CGUIWindow::OnInitWindow();
}

void CGUIWindowHadesRows::OnDeinitWindow(int nextWindowID)
{
  CGUIWindow::OnDeinitWindow(nextWindowID);
  m_moving = false;
  if (!GoesToVideo(nextWindowID))
    Clear();
}

void CGUIWindowHadesRows::SetTexts(std::string_view page,
                                   const std::string& title,
                                   const std::string& text,
                                   const std::string& button,
                                   const std::string& other)
{
  SetProperty("Hades.Rows.Page", std::string(page));
  SetProperty("Hades.Rows.Title", title);
  SetProperty("Hades.Rows.Text", text);
  SetProperty("Hades.Rows.Button", button);
  SetProperty("Hades.Rows.Other", other);
}

void CGUIWindowHadesRows::Fill()
{
  if (!m_filled || m_page == Page::ROWS)
    if (auto config = ReadConfig(m_profile))
      m_config = std::move(*config);
  m_filled = true;
  if (m_page == Page::ROWS && !m_config.pins.Count())
    m_page = Page::ADDONS;
  switch (m_page)
  {
    case Page::ROWS:
      FillRows();
      break;
    case Page::ADDONS:
      FillAddons();
      break;
    case Page::FOLDERS:
      FillFolders();
      break;
  }
}

size_t CGUIWindowHadesRows::Selected()
{
  CGUIMessage message(GUI_MSG_ITEM_SELECTED, GetID(), ID_LIST);
  OnMessage(message);
  return static_cast<size_t>(std::max(0, message.GetParam1()));
}

void CGUIWindowHadesRows::FillRows()
{
  SetTexts("rows", Text(65954), Text(m_moving ? 65972 : 65973), Text(65956), Text(65957));
  m_rows = Arrange(m_config);
  CFileItemList items;
  size_t selected = 0;
  std::string section;
  for (const auto& row : m_rows)
  {
    auto item = std::make_shared<CFileItem>(row.name.empty() ? Text(10005) : row.name);
    item->SetProperty("Kind", "row");
    std::string detail = row.source ? row.addon : Text(10005);
    if (row.where == Where::SHORTCUT)
      detail += " · " + Text(66008);
    item->SetLabel2(row.name == detail ? "" : detail);
    if (row.source)
      item->SetArt("icon", row.source->icon);
    else
      item->SetProperty("State", "away");
    const std::string place = PlaceName(row.where, row.addon.empty() ? Text(10005) : row.addon);
    if (place != section || items.IsEmpty())
      item->SetProperty("Section", place);
    section = place;
    if (m_config.pins[row.pin].key == m_key)
    {
      selected = static_cast<size_t>(items.Size());
      if (m_moving)
        item->SetProperty("Moving", "yes");
    }
    items.Add(std::move(item));
  }
  CGUIMessage bind(GUI_MSG_LABEL_BIND, GetID(), ID_LIST, static_cast<int>(selected), 0, &items);
  OnMessage(bind);
}

void CGUIWindowHadesRows::FillAddons()
{
  m_addons.clear();
  // The add-ons, and the folders of them that are favourites and are not on Home.
  for (const auto& source : Sources({}))
    if (source.kind == Source::Kind::ADDON ||
        m_config.pins.Find(source.key) == m_config.pins.Count())
      m_addons.push_back(source);
  std::ranges::stable_sort(m_addons, {}, [](const Source& source)
                           { return source.kind != Source::Kind::ADDON; });

  SetTexts("addons", Text(65954), Text(m_addons.empty() ? 65974 : 65960), "", "");
  CFileItemList items;
  bool favourites = false;
  for (const auto& source : m_addons)
  {
    auto item = std::make_shared<CFileItem>(source.label);
    item->SetProperty("Kind", "addon");
    item->SetArt("icon", source.icon);
    if (source.kind != Source::Kind::ADDON && !std::exchange(favourites, true))
      item->SetProperty("Section", Text(1036));
    items.Add(std::move(item));
  }
  CGUIMessage bind(GUI_MSG_LABEL_BIND, GetID(), ID_LIST, 0, 0, &items);
  OnMessage(bind);
}

void CGUIWindowHadesRows::AddLines(Folder& folder, int depth)
{
  for (const auto& child : folder.children)
  {
    m_lines.push_back({child.get(), false, depth});
    if (!child->open)
      continue;
    m_lines.push_back({child.get(), true, depth + 1});
    AddLines(*child, depth + 1);
  }
}

std::shared_ptr<CFileItem> CGUIWindowHadesRows::Describe(const Line& line) const
{
  const auto& folder = *line.folder;
  auto item = std::make_shared<CFileItem>(line.all ? Text(folder.IsMenu() ? 65958 : 65959)
                                                   : folder.label);
  item->SetProperty("Depth", std::min(line.depth, MAX_DEPTH));
  if (folder.asked || folder.queued)
  {
    item->SetProperty("Kind", "folder");
    item->SetProperty("State", "waits");
    const bool slow = folder.asked && folder.asked->GetState() == Asked::State::SLOW;
    item->SetLabel2(slow ? Text(66009) : "");
    return item;
  }

  const bool menu = folder.IsMenu() && !line.all;
  const auto mark = [&item, &folder] { item->SetProperty("Mark", folder.ticked ? "on" : "off"); };
  if (!folder.state)
  {
    item->SetProperty("Kind", "folder");
    if (folder.ticked)
      mark();
  }
  else if (menu)
  {
    item->SetProperty("Kind", "folder");
    item->SetProperty("Open", folder.open ? "yes" : "no");
  }
  else if (folder.state == Asked::State::READY || folder.state == Asked::State::EMPTY)
  {
    item->SetProperty("Kind", line.all && folder.IsMenu() ? "tiles" : "titles");
    if (folder.state == Asked::State::EMPTY)
      item->SetLabel2(Text(66011));
    else if (!folder.IsMenu())
      item->SetLabel2(ContentName(folder.titles.content));
    else if (const auto place = Guess(folder))
      item->SetLabel2(PlaceName(*place, {}));
    mark();
  }
  else if (folder.state == Asked::State::WORDS)
  {
    item->SetProperty("Kind", "search");
    item->SetLabel2(Text(65962));
    mark();
  }
  else
  {
    item->SetProperty("Kind", "folder");
    item->SetLabel2(Text(folder.state == Asked::State::CALLS ? 65952 : 66010));
  }
  if (folder.where && folder.ticked && !menu)
    item->SetProperty("Place", PlaceName(*folder.where, m_addon));
  return item;
}

void CGUIWindowHadesRows::FillFolders()
{
  const bool at = !m_lines.empty();
  const Line before = at ? m_lines[std::min(Selected(), m_lines.size() - 1)] : Line{};
  const bool list = GetFocusedControlID() == ID_LIST;

  // The first folder of the add-on is the page itself, and only says what is wrong where it is.
  m_lines.clear();
  int text = 65961;
  int button = 0;
  auto& root = *m_root;
  if (root.asked || root.queued)
    text = root.asked && root.asked->GetState() == Asked::State::SLOW ? 66009 : 65977;
  else if (root.state == Asked::State::CALLS)
  {
    text = 65952;
    button = 65953;
  }
  else if (root.state == Asked::State::FAILED || !root.state)
  {
    text = 66010;
    button = 66015;
  }
  else
  {
    // An add-on can have its titles right there, with some folders. Of a menu, all of it as tiles is
    // what is wanted least.
    if (!root.IsMenu())
      m_lines.push_back({&root, true, 0});
    AddLines(root, 0);
    if (root.IsMenu())
      m_lines.push_back({&root, true, 0});
    if (!Changes().empty())
      button = 190;
  }
  SetTexts("folders", m_addon, Text(text), button ? Text(button) : "", "");
  SetProperty("Hades.Rows.Waits", root.asked || root.queued ? "yes" : "");

  CFileItemList items;
  size_t selected = 0;
  for (const auto& line : m_lines)
  {
    if (at && line.folder == before.folder && line.all == before.all)
      selected = static_cast<size_t>(items.Size());
    items.Add(Describe(line));
  }
  CGUIMessage bind(GUI_MSG_LABEL_BIND, GetID(), ID_LIST, static_cast<int>(selected), 0, &items);
  OnMessage(bind);
  // The skin shows the button on the pass after it has words, and until then it takes no focus.
  m_toButton = IsActive() && list && items.IsEmpty() && button ? 3 : 0;
  if (IsActive() && !at && !items.IsEmpty())
    SET_CONTROL_FOCUS(ID_LIST, 0);
}

std::vector<CGUIWindowHadesRows::Folder*> CGUIWindowHadesRows::Changes() const
{
  std::vector<Folder*> changes;
  const std::function<void(Folder&)> look = [&](Folder& folder)
  {
    if (folder.ticked != folder.where.has_value())
      changes.push_back(&folder);
    for (const auto& child : folder.children)
      look(*child);
  };
  if (m_root)
    look(*m_root);
  return changes;
}

bool CGUIWindowHadesRows::Save(Config config)
{
  if (!WriteConfig(m_profile, m_config, std::move(config)))
    return false;
  if (auto current = ReadConfig(m_profile))
    m_config = std::move(*current);
  return true;
}

void CGUIWindowHadesRows::Open(const Source& source)
{
  m_page = Page::FOLDERS;
  m_lines.clear();
  m_root = std::make_unique<Folder>();
  m_root->label = source.label;
  m_root->url = source.url;
  m_root->note = {Note::Kind::NAME, source.url, {}, {}, {}};
  m_addon = source.label;
  if (const auto pin = m_config.pins.Find(source.key); pin < m_config.pins.Count())
  {
    m_root->where = m_config.pins[pin].where;
    m_root->ticked = true;
  }
  m_root->queued = true;
  Ask();
  Fill();
}

// One at a time, as they are all of the same add-on.
void CGUIWindowHadesRows::Ask()
{
  Folder* next = nullptr;
  bool busy = false;
  const std::function<void(Folder&)> look = [&](Folder& folder)
  {
    busy = busy || folder.asked;
    if (!next && folder.queued)
      next = &folder;
    for (const auto& child : folder.children)
      look(*child);
  };
  look(*m_root);
  if (busy || !next)
    return;
  next->queued = false;
  next->asked = std::make_unique<Asked>(next->url);
}

// Take the answer of an add-on. True where something is not as it was.
bool CGUIWindowHadesRows::Update(Folder& folder)
{
  bool changed = false;
  if (folder.asked)
  {
    const auto state = folder.asked->GetState();
    if (state == Asked::State::WAITS)
      return false;
    if (state == Asked::State::SLOW)
      return std::exchange(folder.state, state) != state;
    folder.state = state;
    folder.titles = folder.asked->GetTitles();
    folder.children.clear();
    const bool root = &folder == m_root.get();
    if (folder.IsMenu() || root)
      for (const auto& child : folder.asked->Children())
      {
        if (!child.folder || child.title || child.label.empty() || PluginId(child.url).empty())
          continue;
        auto& added = folder.children.emplace_back(std::make_unique<Folder>());
        added->label = child.label;
        added->url = child.url;
        added->note = MakeNote(child.url, {}, child.label);
        added->parent = &folder;
        if (const auto pin = m_config.pins.Find(Key(child.url)); pin < m_config.pins.Count())
        {
          added->where = m_config.pins[pin].where;
          added->ticked = true;
        }
      }
    folder.asked.reset();
    // The user pressed it because it is wanted. A folder of folders shows what it has instead.
    if (!root && state == Asked::State::READY)
    {
      if (folder.IsMenu())
        folder.open = true;
      else
        folder.ticked = true;
    }
    changed = true;
  }
  for (const auto& child : folder.children)
    changed = Update(*child) || changed;
  return changed;
}

void CGUIWindowHadesRows::FrameMove()
{
  if (m_profile < 0 || m_profile != ActiveProfile())
  {
    // Nobody opened it as it has to be, or somebody else is using Kodi now.
    if (!std::exchange(m_leaving, true))
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_GUI_ACTION, GetID(), -1,
                                                 static_cast<void*>(new CAction(ACTION_NAV_BACK)));
  }
  else if (m_page == Page::FOLDERS && m_root)
  {
    const bool changed = Update(*m_root);
    Ask();
    if (changed)
      Fill();
    else if (m_toButton && GetFocusedControlID() != ID_LIST)
      m_toButton = 0; // the user moved
    else if (m_toButton && (--m_toButton == 0 || GetFirstFocusableControl(ID_BUTTON)))
    {
      m_toButton = 0;
      SET_CONTROL_FOCUS(ID_BUTTON, 0);
    }
  }
  CGUIWindow::FrameMove();
}

// The section of Home that a folder is of, where its add-on lets it be known.
std::optional<Where> CGUIWindowHadesRows::Guess(const Folder& folder)
{
  const auto clear = [](Content content)
  {
    return content == Content::MOVIES || content == Content::TVSHOWS ||
           content == Content::EPISODES || content == Content::MIXED;
  };
  if (clear(folder.titles.content))
    return PlaceFor(folder.titles.content);
  // The genres next to the last films are those of the films.
  if (folder.parent)
  {
    std::optional<Where> place;
    bool same = true;
    for (const auto& other : folder.parent->children)
      if (clear(other->titles.content))
      {
        const auto its = PlaceFor(other->titles.content);
        same = same && (!place || *place == its);
        place = its;
      }
    if (place && same)
      return place;
  }
  return std::nullopt;
}

std::optional<Where> CGUIWindowHadesRows::PlaceOf(const Folder& folder,
                                                  std::map<const Folder*, Where>& told)
{
  if (const auto place = Guess(folder))
    return place;
  // The lists of one folder go together, so one question does for all of them.
  const Folder* about =
      folder.parent && folder.parent != m_root.get() ? folder.parent : &folder;
  if (const auto it = told.find(about); it != told.end())
    return it->second;
  const std::string name = about == m_root.get() ? m_addon : about->label;
  constexpr std::array PLACES{Where::MOVIES, Where::TVSHOWS, Where::VIDEOS};
  std::vector<std::string> labels;
  for (const auto place : PLACES)
    labels.push_back(PlaceName(place, {}));
  const int choice = KODI::HOME::Select(m_profile, StringUtils::Format(Text(65968), name), labels);
  if (choice < 0)
    return std::nullopt;
  told[about] = PLACES[choice];
  return PLACES[choice];
}

bool CGUIWindowHadesRows::Keep()
{
  const auto changes = Changes();
  auto config = m_config;
  const Folder* first = nullptr;
  size_t rows = 0;
  for (const auto* folder : changes)
    if (!folder->ticked)
      config.pins.Remove(config.pins.Find(Key(folder->url)));
    else if (folder->state != Asked::State::WORDS && !rows++)
      first = folder;

  std::optional<Where> all;
  if (rows == 1)
  {
    all = AskPlace(m_profile, config, first == m_root.get() ? m_addon : first->label, first->url,
                   Guess(*first).value_or(Where::VIDEOS));
    if (!all)
      return false;
  }
  else if (first)
  {
    std::vector<std::string> labels{Text(65970)};
    std::vector<std::optional<Where>> places{std::nullopt};
    if (HasRoom(config, first->url, Where::OWN))
    {
      const std::string own = PlaceName(Where::OWN, m_root->note.kind == Note::Kind::NAME
                                                        ? m_addon
                                                        : first->note.name);
      labels.push_back(StringUtils::Format(Text(65964), own));
      places.emplace_back(Where::OWN);
    }
    labels.push_back(PlaceName(Where::ROW, {}) + " · " + Text(66007));
    places.emplace_back(Where::ROW);
    const int choice = KODI::HOME::Select(m_profile, Text(65963), labels);
    if (choice < 0)
      return false;
    all = places[choice];
  }

  std::vector<Where> used;
  std::map<const Folder*, Where> told;
  bool full = false;
  for (auto* folder : changes)
  {
    if (!folder->ticked)
      continue;
    const auto where = folder->state == Asked::State::WORDS ? std::make_optional(Where::SEARCH)
                       : all                               ? all
                                                           : PlaceOf(*folder, told);
    if (!where)
      return false;
    auto note = folder->note;
    if (*where == Where::SEARCH && note.kind == Note::Kind::NAME)
    {
      note.kind = Note::Kind::FOLDER;
      note.name = folder->label;
    }
    if (!Put(config, note, *where))
    {
      full = true;
      continue;
    }
    used.push_back(*where);
    if (m_key.empty())
      m_key = Key(folder->url);
  }
  if (!Save(std::move(config)))
  {
    Notify(m_addon, Text(66020));
    return false;
  }
  for (const auto* folder : changes)
    if (folder->ticked && folder->state == Asked::State::READY)
      KeepTitles(folder->url, folder->titles);
  std::ranges::for_each(used, ShowSection);
  if (full)
    NotifyNoRoom(m_addon);
  else
  {
    const bool searches = std::ranges::all_of(used, [](Where where) { return where == Where::SEARCH; });
    Notify(m_addon, Text(used.empty() ? 66012 : searches ? 66022 : 66021));
  }
  m_page = Page::ROWS;
  m_root.reset();
  m_lines.clear();
  Fill();
  SET_CONTROL_FOCUS(ID_LIST, 0);
  return true;
}

// Go to the page before this one. False where there is none.
bool CGUIWindowHadesRows::Back()
{
  if (m_profile < 0)
    return false;
  if (m_moving)
  {
    m_moving = false;
    Fill();
    return true;
  }
  if (m_page == Page::FOLDERS)
  {
    if (!Changes().empty())
    {
      const int choice =
          KODI::HOME::Select(m_profile, Text(65975), {Text(190), Text(65976)});
      if (choice < 0)
        return true;
      if (choice == 0)
      {
        Keep();
        return true;
      }
    }
    m_root.reset();
    m_lines.clear();
    m_page = Page::ADDONS;
  }
  else if (m_page == Page::ADDONS && m_config.pins.Count())
    m_page = Page::ROWS;
  else
    return false;
  Fill();
  SET_CONTROL_FOCUS(ID_LIST, 0);
  return true;
}

void CGUIWindowHadesRows::Move(bool down)
{
  const auto it = std::ranges::find_if(
      m_rows, [this](const Placed& row) { return m_config.pins[row.pin].key == m_key; });
  if (it == m_rows.end() || (down ? it + 1 == m_rows.end() : it == m_rows.begin()))
    return;
  const auto& other = down ? *(it + 1) : *(it - 1);
  if (other.where != it->where && !(OnFirstPage(other.where) && OnFirstPage(it->where)))
    return; // To another place it goes by its name, not by its order.
  auto config = m_config;
  const auto entry = [](const Placed& row)
  {
    return row.where == Where::OWN && row.source ? std::string(PluginId(row.source->url))
                                                 : std::string{};
  };
  const std::string mine = entry(*it);
  const std::string its = entry(other);
  if (mine != its)
  {
    // The rows of an add-on with an entry of its own stay together: it goes past the other one whole.
    if (mine.empty() || its.empty())
      return;
    std::vector<size_t> places;
    std::vector<std::string> order;
    for (const std::string& next : {down ? its : mine, down ? mine : its})
      for (const auto& row : m_rows)
        if (entry(row) == next)
        {
          places.push_back(row.pin);
          order.push_back(m_config.pins[row.pin].key);
        }
    std::ranges::sort(places);
    for (size_t i = 0; i < places.size(); ++i)
      if (const auto from = config.pins.Find(order[i]); from != places[i])
        config.pins.Swap(places[i], from);
  }
  else if (!config.pins.Swap(it->pin, other.pin))
    return;
  if (Save(std::move(config)))
    Fill();
}

void CGUIWindowHadesRows::PressRow(size_t index)
{
  if (index >= m_rows.size())
    return;
  const auto row = m_rows[index];
  m_key = m_config.pins[row.pin].key;

  enum class Edit
  {
    MOVE,
    PLACE,
    RENAME,
    REMOVE
  };
  std::vector<Edit> edits;
  std::vector<std::string> labels;
  const auto add = [&edits, &labels](int label, Edit edit)
  {
    labels.push_back(Text(label));
    edits.push_back(edit);
  };
  if (m_rows.size() > 1)
    add(116, Edit::MOVE);
  if (row.source)
  {
    if (row.source->kind != Source::Kind::ACTION)
      add(65971, Edit::PLACE);
    add(118, Edit::RENAME);
  }
  add(1210, Edit::REMOVE);
  const int choice = KODI::HOME::Select(m_profile, row.name, labels);
  if (choice < 0)
    return;

  std::optional<Config> config = m_config;
  switch (edits[choice])
  {
    case Edit::MOVE:
      m_moving = true;
      Fill();
      return;
    case Edit::PLACE:
    {
      const auto where = AskPlace(m_profile, m_config, row.name, row.source->url, Where::MOVIES,
                                  row.where != Where::SEARCH);
      if (!where || !config->pins.Put(row.pin, *where))
        return;
      ShowSection(*where);
      break;
    }
    case Edit::RENAME:
      config = Rename(m_config, *row.source, row.name);
      break;
    case Edit::REMOVE:
      // The next one takes its place in the list.
      if (m_rows.size() > 1)
        m_key = m_config.pins[m_rows[index + 1 < m_rows.size() ? index + 1 : index - 1].pin].key;
      config->pins.Remove(row.pin);
      break;
  }
  if (config && m_profile == ActiveProfile() && !Save(std::move(*config)))
    Notify(row.name, Text(66020));
  Fill();
}

void CGUIWindowHadesRows::PressAddon(size_t index)
{
  if (index >= m_addons.size())
    return;
  const auto source = m_addons[index];
  if (source.kind == Source::Kind::ADDON)
  {
    Open(source);
    return;
  }
  // A favourite is one folder, and there is nothing to choose in it.
  const auto where = AskPlace(m_profile, m_config, source.label, source.url, Where::VIDEOS);
  auto config = m_config;
  if (!where || !Put(config, {Note::Kind::NAME, source.url, {}, {}, {}}, *where))
    return;
  ShowSection(*where);
  if (Save(std::move(config)))
  {
    m_key = source.key;
    m_page = Page::ROWS;
  }
  Fill();
}

void CGUIWindowHadesRows::PressFolder(size_t index)
{
  if (index >= m_lines.size())
    return;
  const auto line = m_lines[index];
  auto& folder = *line.folder;
  if (folder.asked || folder.queued)
    return;
  if (folder.ticked && !folder.state)
    folder.ticked = false; // It is on Home, and there is no need to ask the add-on to take it off.
  else if (folder.state == Asked::State::CALLS)
  {
    CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(
        WINDOW_VIDEO_NAV, std::vector<std::string>{folder.url, "return"});
    return;
  }
  else if (!folder.state || folder.state == Asked::State::FAILED)
  {
    folder.queued = true;
    Ask();
  }
  else if (folder.IsMenu() && !line.all)
    folder.open = !folder.open;
  else
    folder.ticked = !folder.ticked;
  Fill();
}

void CGUIWindowHadesRows::PressButton(bool other)
{
  if (m_page == Page::ROWS)
  {
    if (!other)
      m_page = Page::ADDONS;
    else if (auto config = AddSearch(m_profile, m_config);
             config && m_profile == ActiveProfile() && !Save(std::move(*config)))
      Notify(Text(137), Text(66020));
    Fill();
    SET_CONTROL_FOCUS(ID_LIST, 0);
    return;
  }
  if (m_page != Page::FOLDERS || !m_root || other)
    return;
  if (m_root->state == Asked::State::CALLS)
    CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(
        WINDOW_VIDEO_NAV, std::vector<std::string>{m_root->url, "return"});
  else if (!m_root->state || m_root->state == Asked::State::FAILED)
  {
    m_root->queued = true;
    Ask();
    Fill();
  }
  else
    Keep();
}

bool CGUIWindowHadesRows::OnAction(const CAction& action)
{
  const int id = action.GetID();
  if (m_moving && m_profile >= 0)
  {
    if (id == ACTION_MOVE_UP || id == ACTION_MOVE_DOWN)
      Move(id == ACTION_MOVE_DOWN);
    else if (id == ACTION_SELECT_ITEM || id == ACTION_NAV_BACK || id == ACTION_PREVIOUS_MENU)
      Back();
    else
      return CGUIWindow::OnAction(action);
    return true;
  }
  if ((id == ACTION_NAV_BACK || id == ACTION_PREVIOUS_MENU) && Back())
    return true;
  if (id == ACTION_CONTEXT_MENU && m_page == Page::ROWS && GetFocusedControlID() == ID_LIST)
  {
    PressRow(Selected());
    return true;
  }
  return CGUIWindow::OnAction(action);
}

bool CGUIWindowHadesRows::OnMessage(CGUIMessage& message)
{
  if (message.GetMessage() == GUI_MSG_CLICKED && m_profile >= 0)
  {
    const int control = message.GetSenderId();
    if (control == ID_BUTTON || control == ID_OTHER)
    {
      m_moving = false;
      PressButton(control == ID_OTHER);
      return true;
    }
    if (control == ID_LIST &&
        (message.GetParam1() == ACTION_SELECT_ITEM || message.GetParam1() == ACTION_MOUSE_LEFT_CLICK))
    {
      if (m_moving)
      {
        Back();
        return true;
      }
      const size_t line = Selected();
      switch (m_page)
      {
        case Page::ROWS:
          PressRow(line);
          break;
        case Page::ADDONS:
          PressAddon(line);
          break;
        case Page::FOLDERS:
          PressFolder(line);
          break;
      }
      return true;
    }
  }
  return CGUIWindow::OnMessage(message);
}
