/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "HomeShelves.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "TextureCache.h"
#include "TextureCacheJob.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "filesystem/PluginRequest.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIBaseContainer.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIWindow.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "guilib/listproviders/DirectoryProvider.h"
#include "interfaces/generic/ScriptText.h"
#include "jobs/JobManager.h"
#include "utils/JSONVariantParser.h"
#include "utils/JSONVariantWriter.h"
#include "utils/SmallFile.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "video/VideoDatabase.h"
#include "video/VideoInfoTag.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <utility>

using namespace std::chrono_literals;

namespace KODI::HOME
{
namespace
{
constexpr int ID_MENU = 9000;

// How many cards a row has. The last one opens the folder, that has them all.
constexpr int MAX_TITLES = 20;
constexpr int MAX_TILES = 40;

// Passing over a section on the way to another asks no add-on for anything.
constexpr auto SETTLE = 400ms;
// How long what an add-on answered serves, before opening the section asks for it again.
constexpr auto FRESH = 10min;
// An add-on that failed is asked again, as the network can take a while after the start.
constexpr auto FIRST_RETRY = 15s;
constexpr auto SECOND_RETRY = 60s;
// The other rows of an add-on that did not answer in all its time do not wait the same each.
constexpr auto REST = 120s;

constexpr size_t MAX_LOADING = 2;
constexpr size_t ROWS_AHEAD = 2;
constexpr size_t SPARE_PLACES = 2;
constexpr int FOCUS_FRAMES = 5;

constexpr const char* COPIES_FOLDER = "special://profile/hades-home/";
constexpr size_t MAX_COPY = 512 * 1024;
constexpr size_t MAX_ADDRESS = 8192;
constexpr size_t MAX_PLOT = 1200;
constexpr int COPY_VERSION = 1;

constexpr std::array ART{"poster", "landscape", "fanart",          "thumb",
                         "icon",   "clearlogo", "tvshow.poster", "tvshow.fanart"};

struct SectionName
{
  const char* name;
  const char* menu; //!< the property id of its entry in the main menu
};
// The place in this list, from 1, is its number in the ids of the skin.
constexpr std::array SECTIONS{SectionName{"movies", "movies"}, SectionName{"tvshows", "tvshows"},
                              SectionName{"videos", "video"},  SectionName{"own1", "own1"},
                              SectionName{"own2", "own2"},     SectionName{"own3", "own3"}};

int Id(std::string_view section, size_t slot, int part)
{
  const auto it = std::ranges::find(SECTIONS, section, &SectionName::name);
  return 30000 + static_cast<int>(it - SECTIONS.begin() + 1) * 1000 + static_cast<int>(slot) * 10 +
         part;
}

int Part(Look look)
{
  return look == Look::POSTER ? 1 : look == Look::LANDSCAPE ? 2 : 3;
}
constexpr int PART_BUTTON = 4;

// Whether a control of the skin is of a row, also where there is no row for it any more.
bool IsOfRow(int control)
{
  const int number = control - Id(SECTIONS.front().name, 0, 0);
  const int slot = number % 1000 / 10;
  const int part = number % 10;
  return number > 0 && number < static_cast<int>(SECTIONS.size()) * 1000 && slot > 0 &&
         slot <= static_cast<int>(MAX_ROWS) && part > 0 && part <= PART_BUTTON;
}

// The folder of the profile in use, for a job that can still run when there is another.
std::string CopiesFolder()
{
  return CSpecialProtocol::TranslatePath(COPIES_FOLDER);
}

std::string CopyPath(const std::string& folder, const std::string& url)
{
  return folder + Key(url) + ".json";
}

std::string Cut(std::string text, size_t size)
{
  if (text.size() <= size)
    return text;
  while (size > 0 && (static_cast<unsigned char>(text[size]) & 0xC0) == 0x80)
    --size;
  text.resize(size);
  return text;
}

bool IsMore(const CFileItem& item)
{
  return item.GetProperty("node.type").asString() == "target_folder";
}

Entry Describe(const CFileItem& item)
{
  Entry entry;
  entry.folder = item.IsFolder();
  entry.plays = !entry.folder && (item.GetProperty("isplayable").asBoolean() || !item.IsPlugin());
  entry.poster = item.HasArt("poster");
  entry.apart = item.SortsOnTop() || item.SortsOnBottom();
  if (item.HasVideoInfoTag())
  {
    const auto& tag = *item.GetVideoInfoTag();
    entry.type = tag.m_type;
    entry.told = tag.HasYear() || tag.GetDuration() > 0 || !tag.m_strPlot.empty();
  }
  return entry;
}

// Many add-ons give a poster as the plain picture of a title, and only the picture tells. It goes to
// the cache of images, where the row takes it from. Not on the thread of the interface.
bool IsUpright(const CFileItem& item)
{
  const std::string image = item.HasArt("thumb") ? item.GetArt("thumb") : item.GetArt("icon");
  CTextureDetails details;
  return !image.empty() &&
         CServiceBroker::GetTextureCache()->CacheImage(image, details) && details.width > 0 &&
         details.height > details.width;
}

CVariant PackItem(const CFileItem& item)
{
  CVariant packed(CVariant::VariantTypeObject);
  packed["path"] = item.GetPath();
  packed["label"] = item.GetLabel();
  packed["folder"] = item.IsFolder();
  packed["plays"] = item.GetProperty("isplayable").asBoolean();
  packed["art"] = CVariant(CVariant::VariantTypeObject);
  for (const char* type : ART)
    if (item.HasArt(type) && item.GetArt(type).size() <= MAX_ADDRESS)
      packed["art"][type] = item.GetArt(type);
  if (!item.HasVideoInfoTag())
    return packed;

  const auto& tag = *item.GetVideoInfoTag();
  CVariant& video = packed["video"];
  video = CVariant(CVariant::VariantTypeObject);
  video["type"] = tag.m_type;
  video["title"] = tag.m_strTitle;
  video["show"] = tag.m_strShowTitle;
  video["plot"] = Cut(tag.m_strPlot, MAX_PLOT);
  video["genre"] = tag.m_genre;
  video["year"] = tag.HasYear() ? tag.GetYear() : 0;
  video["rating"] = tag.GetRating().rating;
  video["seconds"] = tag.GetDuration();
  video["season"] = tag.m_iSeason;
  video["episode"] = tag.m_iEpisode;
  if (tag.IsPlayCountSet())
    video["seen"] = tag.GetPlayCount();
  const auto resume = tag.GetResumePoint();
  if (resume.IsPartWay())
  {
    video["at"] = resume.timeInSeconds;
    video["of"] = resume.totalTimeInSeconds;
  }
  return packed;
}

std::shared_ptr<CFileItem> UnpackItem(const CVariant& packed, std::string_view addon)
{
  const std::string path = packed["path"].asString();
  // It is played or opened when it is pressed, so only the same add-on can be on the other side.
  if (path.size() > MAX_ADDRESS || PluginId(path) != addon)
    return {};
  auto item = std::make_shared<CFileItem>(packed["label"].asString());
  item->SetPath(path);
  item->SetFolder(packed["folder"].asBoolean());
  if (packed["plays"].asBoolean())
    item->SetProperty("IsPlayable", "true");
  for (const char* type : ART)
    if (const std::string image = packed["art"][type].asString(); !image.empty())
      item->SetArt(type, image);
  const CVariant& video = packed["video"];
  if (!video.isObject())
    return item;

  auto& tag = *item->GetVideoInfoTag();
  tag.m_type = video["type"].asString();
  tag.SetTitle(video["title"].asString());
  tag.SetShowTitle(video["show"].asString());
  tag.SetPlot(video["plot"].asString());
  std::vector<std::string> genres;
  if (video["genre"].isArray())
    for (auto it = video["genre"].begin_array(); it != video["genre"].end_array(); ++it)
      genres.push_back(it->asString());
  tag.SetGenre(std::move(genres));
  if (const int year = video["year"].asInteger32(); year > 0)
    tag.SetYear(year);
  if (const float rating = video["rating"].asFloat(); rating > 0)
    tag.SetRating(rating);
  tag.SetDuration(video["seconds"].asInteger32());
  tag.m_iSeason = video["season"].asInteger32(-1);
  tag.m_iEpisode = video["episode"].asInteger32(-1);
  if (video.isMember("seen"))
    tag.SetPlayCount(video["seen"].asInteger32());
  if (const double total = video["of"].asDouble(); total > 0)
    tag.SetResumePoint(video["at"].asDouble(), total, {});
  return item;
}

std::shared_ptr<CFileItem> MakeMore(const std::string& url)
{
  auto item = std::make_shared<CFileItem>(Text(66014));
  item->SetPath(url);
  item->SetFolder(true);
  item->SetArt("icon", "DefaultFolder.png");
  item->SetProperty("node.target", "videos");
  item->SetProperty("node.type", "target_folder");
  return item;
}

// On any thread. Not to have a copy the next time is no reason to tell the user anything.
void WriteCopy(const std::string& folder, const std::string& url, const Titles& titles)
{
  const std::string text = PackTitles(titles, url);
  if (text.empty() || text.size() > MAX_COPY)
  {
    // What was there before is not what it has now.
    if (const auto old = CopyPath(folder, url); XFILE::CFile::Exists(old))
      XFILE::CFile::Delete(old);
    return;
  }
  if (!XFILE::CDirectory::Exists(folder) && !XFILE::CDirectory::Create(folder))
    return;
  WriteSmallFile(CopyPath(folder, url), text);
}

// Only what WriteCopy() can have written, for a folder that is not on Home any more.
void SweepCopies(const std::string& folder, const std::set<std::string, std::less<>>& keys)
{
  CFileItemList files;
  if (!XFILE::CDirectory::Exists(folder) ||
      !XFILE::CDirectory::GetDirectory(folder, files, "", XFILE::DIR_FLAG_BYPASS_CACHE))
    return;
  for (const auto& file : files)
  {
    std::string name = URIUtils::GetFileName(file->GetPath());
    if (name.ends_with(".new"))
      name.resize(name.size() - 4);
    if (!name.ends_with(".json"))
      continue;
    name.resize(name.size() - 5);
    if (name.size() == Pins::KEY_SIZE &&
        name.find_first_not_of("0123456789abcdef") == std::string::npos && !keys.contains(name))
      XFILE::CFile::Delete(file->GetPath());
  }
}

bool Playing()
{
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  return player && player->IsPlayingVideo();
}
} // namespace

std::string PackTitles(const Titles& titles, const std::string& url)
{
  const auto addon = PluginId(url);
  CVariant packed(CVariant::VariantTypeObject);
  packed["version"] = COPY_VERSION;
  packed["content"] = static_cast<int>(titles.content);
  packed["look"] = static_cast<int>(titles.look);
  packed["more"] = false;
  packed["items"] = CVariant(CVariant::VariantTypeArray);
  for (const auto& item : titles.items)
  {
    if (IsMore(*item))
      packed["more"] = true;
    else if (item->GetPath().size() > MAX_ADDRESS || PluginId(item->GetPath()) != addon)
      return {}; // An address of elsewhere can hold a key that is only good for a while.
    else
      packed["items"].push_back(PackItem(*item));
  }
  std::string text;
  return CJSONVariantWriter::Write(packed, text, true) ? text : std::string{};
}

std::optional<Titles> UnpackTitles(const std::string& text, const std::string& url)
{
  CVariant packed;
  if (text.empty() || !CJSONVariantParser::Parse(text, packed) || !packed.isObject() ||
      packed["version"].asInteger32() != COPY_VERSION || !packed["items"].isArray())
    return std::nullopt;
  const int content = packed["content"].asInteger32(-1);
  const int look = packed["look"].asInteger32(-1);
  if (content < 0 || content > static_cast<int>(Content::FOLDERS) || look < 0 ||
      look > static_cast<int>(Look::TILES) || packed["items"].size() > MAX_TILES)
    return std::nullopt;

  Titles titles{static_cast<Content>(content), static_cast<Look>(look), {}};
  for (auto it = packed["items"].begin_array(); it != packed["items"].end_array(); ++it)
    if (auto item = UnpackItem(*it, PluginId(url)))
      titles.items.push_back(std::move(item));
  if (packed["more"].asBoolean() && !titles.items.empty())
    titles.items.push_back(MakeMore(url));
  return titles;
}

void KeepTitles(const std::string& url, const Titles& titles)
{
  CServiceBroker::GetJobManager()->Submit([folder = CopiesFolder(), url, titles]
                                          { WriteCopy(folder, url, titles); });
}

// Written on the thread that lists the folder, and read once the state of the request says that it
// is there.
struct Asked::Heard
{
  Catalogue catalogue;
  std::vector<Child> children;
};

Asked::Asked(const std::string& url)
  : m_heard(std::make_shared<Heard>()),
    m_request(std::make_shared<CPluginRequest>()),
    m_start(Clock::now())
{
  m_request->deadline = m_start + LIMIT;
  m_request->text =
      std::make_shared<CScriptText>(std::nullopt, LIMIT, CScriptText::Run::BACKGROUND);
  m_request->choose =
      [heard = m_heard, url, more = Text(66014)](CPluginRequest& request, CFileItemList& items)
  {
    std::vector<Entry> entries;
    for (const auto& item : items)
      entries.push_back(Describe(*item));
    heard->catalogue = Judge(items.GetContent(), entries);
    const auto& shown = heard->catalogue.shown;
    if (heard->catalogue.content == Content::UNKNOWN && heard->catalogue.look == Look::LANDSCAPE &&
        IsUpright(*items[static_cast<int>(shown.front())]))
      heard->catalogue.look = Look::POSTER;
    for (size_t i = 0; i < entries.size(); ++i)
    {
      const auto& item = *items[static_cast<int>(i)];
      const bool action = IsAction(item);
      if ((item.IsFolder() || action) && !entries[i].apart)
        heard->children.push_back({PlainText(item.GetLabel()), item.GetPath(), !action,
                                   heard->catalogue.content != Content::FOLDERS &&
                                       std::ranges::binary_search(shown, i)});
    }

    const bool tiles = heard->catalogue.look == Look::TILES;
    const auto limit = static_cast<size_t>(tiles ? MAX_TILES : MAX_TITLES);
    CFileItemList chosen;
    for (const size_t index : heard->catalogue.shown)
      if (chosen.Size() < static_cast<int>(limit))
        chosen.Add(items[static_cast<int>(index)]);
    chosen.SetPath(items.GetPath());
    // Every genre is there. Of the titles there can be another page, that only the folder has.
    if (!chosen.IsEmpty() && (!tiles || heard->catalogue.shown.size() > limit))
      request.more = more;
    items.ClearItems();
    items.Append(chosen);

    // What was seen, and how far, as the list of the videos has it.
    if (CVideoDatabase database; !tiles && database.Open())
      database.GetPlayCounts(url, items);
  };
  m_provider = std::make_unique<CDirectoryProvider>(
      url, WINDOW_HOME, m_request, std::vector<std::shared_ptr<const CFileItem>>{});
  m_provider->Update(true);
}

Asked::~Asked()
{
  m_request->wanted = false;
  m_request->text->Leave();
}

std::function<bool()> Asked::Waits() const
{
  return [request = m_request]
  {
    return request->state == CPluginRequest::State::LOADING &&
           Clock::now() < request->deadline;
  };
}

bool Asked::TimedOut() const
{
  return m_request->state == CPluginRequest::State::LOADING && Clock::now() >= m_request->deadline;
}

Asked::State Asked::GetState() const
{
  const auto& text = *m_request->text;
  const auto nothing = [&text](State state)
  { return text.Asked() ? State::WORDS : text.Called() ? State::CALLS : state; };
  switch (m_request->state.load())
  {
    case CPluginRequest::State::READY:
      return State::READY;
    case CPluginRequest::State::EMPTY:
      return nothing(State::EMPTY);
    case CPluginRequest::State::FAILED:
      return nothing(State::FAILED);
    case CPluginRequest::State::LOADING:
      break;
  }
  const auto now = Clock::now();
  if (now >= m_request->deadline)
    return nothing(State::FAILED);
  return now - m_start < SLOW ? State::WAITS : State::SLOW;
}

Titles Asked::GetTitles() const
{
  if (m_request->state != CPluginRequest::State::READY)
    return {};
  return {m_heard->catalogue.content, m_heard->catalogue.look, m_request->items};
}

const std::vector<Asked::Child>& Asked::Children() const
{
  static const std::vector<Child> none;
  const auto state = m_request->state.load();
  return state == CPluginRequest::State::READY || state == CPluginRequest::State::EMPTY
             ? m_heard->children
             : none;
}

Shelves::Shelves(CGUIWindow& window) : m_window(window)
{
}

Shelves::~Shelves() = default;

CGUIBaseContainer* Shelves::List(int id) const
{
  return dynamic_cast<CGUIBaseContainer*>(m_window.GetControl(id));
}

void Shelves::Set(const std::string& name, const std::string& value)
{
  if (value.empty() && !m_properties.contains(name))
    return;
  m_window.SetProperty(name, value);
  if (value.empty())
    m_properties.erase(name);
  else
    m_properties.insert(name);
}

void Shelves::Clear()
{
  for (const auto& shelf : m_shelves)
    Hide(*shelf);
  m_shelves.clear();
  m_copies.reset();
  m_keys.clear();
  m_places.clear();
  m_resting.clear();
  m_away.reset();
  m_needsPlaces = false;
  m_focus = m_focusFrames = 0;
  m_profile = -1;
  while (!m_properties.empty())
    Set(std::string(*m_properties.begin()), "");
}

void Shelves::Load(int profile)
{
  if (profile != m_profile)
    Clear();
  m_profile = profile;
  // Without rows here there is nothing else to look at, and Home opens as if this did not exist.
  const auto pins = ReadPins(profile);
  const auto config = pins && pins->HasRows() ? ReadConfig(profile) : std::nullopt;
  if (!config)
  {
    if (pins)
      ReadCopies({}); // the last ones go
    Clear();
    return;
  }

  auto before = std::exchange(m_shelves, {});
  std::map<std::string, size_t, std::less<>> rows;
  std::set<std::string, std::less<>> labels;
  std::set<std::string, std::less<>> away;
  for (auto& placed : Arrange(*config))
  {
    if (!placed.away.empty() && !OnFirstPage(placed.where))
      away.insert(placed.away);
    if (placed.section.empty() || !placed.source)
      continue;
    const auto known = std::ranges::find_if(
        before, [&placed](const auto& shelf) { return shelf && shelf->source.key == placed.source->key; });
    auto shelf = known == before.end() ? std::make_unique<Shelf>() : std::move(*known);
    if (shelf->section != placed.section || shelf->slot != placed.slot)
    {
      Hide(*shelf);
      shelf->state.clear();
    }
    // An add-on that was updated can have something else to say.
    if (!shelf->watch || shelf->watch->Changed())
    {
      shelf->watch = std::make_unique<Watch>(*placed.source);
      shelf->asked.reset();
      shelf->answered.reset();
      shelf->failures = 0;
      shelf->retry = {};
      shelf->calls = false;
    }
    shelf->section = placed.section;
    shelf->slot = placed.slot;
    shelf->name = placed.name;
    shelf->addon = placed.addon;
    shelf->source = std::move(*placed.source);
    rows[shelf->section] = shelf->slot;

    const std::string name = "Hades.Home." + shelf->section + "." + std::to_string(shelf->slot) + ".";
    labels.insert(name);
    Set(name + "Label", shelf->name);
    Set(name + "AddOn", shelf->section.starts_with("own") ? "" : shelf->addon);
    Set(name + "Icon", shelf->source.icon);
    if (shelf->section.starts_with("own"))
    {
      Set("Hades.Home." + shelf->section + ".Label", shelf->addon);
      Set("Hades.Home." + shelf->section + ".Icon", shelf->source.icon);
      Set("Hades.Home." + shelf->section + ".Path",
          "plugin://" + std::string(PluginId(shelf->source.url)) + "/");
    }
    m_shelves.push_back(std::move(shelf));
  }
  for (const auto& shelf : before)
    if (shelf)
      Hide(*shelf);

  // The rows and the entries that are not there any more
  const auto properties = m_properties;
  for (const auto& property : properties)
  {
    const auto row = property.rfind('.') + 1;
    const auto section = property.substr(11, property.find('.', 11) - 11);
    if (property.find('.', 11) + 1 == row ? !rows.contains(section)
                                          : !labels.contains(property.substr(0, row)))
      Set(property, "");
  }

  m_away = away.empty() ? nullptr : std::make_unique<Watch>(std::move(away));
  m_needsPlaces = false;
  for (const auto& [section, count] : rows)
  {
    Set("Hades.Home." + section + ".Count", std::to_string(count));
    auto& places = m_places[section];
    if (places < count)
    {
      // Some to spare, so that one more does not take loading Home again.
      places = std::min(count + SPARE_PLACES, MAX_ROWS);
      m_needsPlaces = true;
    }
    Set("Hades.Home." + section + ".Slots", std::to_string(places));
  }
  std::erase_if(m_places, [&rows](const auto& place) { return !rows.contains(place.first); });
  ReadCopies(config->pins);
  SetStates();
}

void Shelves::ReadCopies(const Pins& pins)
{
  std::set<std::string, std::less<>> keys;
  for (size_t i = 0; i < pins.Count(); ++i)
    if (!OnFirstPage(pins[i].where))
      keys.insert(pins[i].key);
  std::vector<std::string> urls;
  for (const auto& shelf : m_shelves)
    if (!std::exchange(shelf->looked, true) && shelf->titles.items.empty())
      urls.push_back(shelf->source.url);
  const std::string wanted = StringUtils::Join(keys, " ");
  if (wanted == m_keys && urls.empty())
    return;
  m_keys = wanted;
  m_copies = std::make_shared<Copies>();
  CServiceBroker::GetJobManager()->Submit(
      [copies = m_copies, folder = CopiesFolder(), keys = std::move(keys), urls = std::move(urls)]
      {
        for (const auto& url : urls)
          if (auto titles =
                  UnpackTitles(KODI::UTILS::ReadSmallFile(CopyPath(folder, url), MAX_COPY), url))
            copies->found.insert_or_assign(Key(url), std::move(*titles));
        copies->done = true;
        SweepCopies(folder, keys);
      },
      CJob::PRIORITY_NORMAL);
}

void Shelves::TakeCopies()
{
  if (!m_copies || !m_copies->done)
    return;
  for (const auto& shelf : m_shelves)
  {
    const auto copy = m_copies->found.find(shelf->source.key);
    if (copy == m_copies->found.end() || shelf->answered || !shelf->titles.items.empty())
      continue;
    shelf->titles = std::move(copy->second);
    shelf->copied = true;
  }
  m_copies.reset();
}

void Shelves::Unload()
{
  for (const auto& shelf : m_shelves)
    Hide(*shelf);
  // The file that is loaded next has a place for every row.
  m_needsPlaces = false;
}

void Shelves::Leave(int nextWindow)
{
  m_focus = 0;
  // Coming back from a title, its marks can have changed, and what there is to go on with.
  const Shelf* left = GoesToVideo(nextWindow) ? Find(m_window.GetFocusedControlID()) : nullptr;
  for (const auto& shelf : m_shelves)
  {
    shelf->asked.reset();
    shelf->pressed = false;
    if (left && shelf->section == left->section &&
        PluginId(shelf->source.url) == PluginId(left->source.url))
      shelf->renew = true;
    else if (left && shelf->titles.items.empty() &&
             PluginId(shelf->source.url) == PluginId(left->source.url))
      shelf->renew = true; // what the user answered can be what it waited for in the others, too
  }
  m_section.clear();
}

std::string Shelves::OpenSection() const
{
  const auto* menu = List(ID_MENU);
  const auto item = menu ? menu->GetListItem(0) : nullptr;
  const std::string id = item ? item->GetProperty("id").asString() : std::string{};
  const auto it = std::ranges::find(SECTIONS, id, &SectionName::menu);
  return it == SECTIONS.end() ? std::string{} : it->name;
}

Shelves::Shelf* Shelves::Find(int control) const
{
  const auto it = std::ranges::find_if(m_shelves,
                                       [control](const auto& shelf)
                                       {
                                         const int first = Id(shelf->section, shelf->slot, 0);
                                         return control > first && control <= first + PART_BUTTON;
                                       });
  return it == m_shelves.end() ? nullptr : it->get();
}

void Shelves::Show(Shelf& shelf)
{
  if (shelf.titles.items.empty())
  {
    Hide(shelf);
    return;
  }
  const int id = Id(shelf.section, shelf.slot, Part(shelf.titles.look));
  if (shelf.list && shelf.list != id)
    Hide(shelf);
  auto* list = List(id);
  if (!list)
    return;
  // A list that had others keeps its place by the address of the one that is chosen.
  list->SetListProvider(std::make_unique<CDirectoryProvider>(shelf.source.url, m_window.GetID(),
                                                             nullptr, shelf.titles.items));
  shelf.list = id;
}

void Shelves::Hide(Shelf& shelf)
{
  if (auto* list = shelf.list ? List(shelf.list) : nullptr)
  {
    CGUIMessage first(GUI_MSG_ITEM_SELECT, m_window.GetID(), shelf.list, 0);
    list->OnMessage(first);
    // Containers ignore a label reset while they still have a provider.
    list->SetListProvider(nullptr);
    CGUIMessage reset(GUI_MSG_LABEL_RESET, m_window.GetID(), shelf.list);
    list->OnMessage(reset);
  }
  shelf.list = 0;
}

void Shelves::TakeAnswer(Shelf& shelf)
{
  const auto state = shelf.asked->GetState();
  if (state == Asked::State::WAITS || state == Asked::State::SLOW)
    return;

  const auto now = Clock::now();
  const std::string& url = shelf.source.url;
  const bool had = !shelf.titles.items.empty();
  shelf.pressed = shelf.renew = shelf.calls = false;
  if (state == Asked::State::READY)
  {
    const bool first = !shelf.answered;
    auto titles = shelf.asked->GetTitles();
    shelf.answered = now;
    shelf.failures = 0;
    // It answers again, so what could not be loaded from it does not wait for its turn.
    m_resting.erase(std::string(PluginId(url)));
    for (const auto& other : m_shelves)
      if (other->failures && PluginId(other->source.url) == PluginId(url))
        other->retry = now;
    // What is the same stays as it is, with its pictures. After a copy it is only the same to the
    // eye: the add-on gives its titles a menu, too. Of titles that are not packed nothing is known,
    // and the addresses that they have now are the ones that work.
    const std::string packed = PackTitles(titles, url);
    if (first || !had || packed.empty() || packed != PackTitles(shelf.titles, url))
    {
      shelf.titles = std::move(titles);
      KeepTitles(url, shelf.titles);
      if (shelf.list || !had)
        Show(shelf);
    }
  }
  else if (state == Asked::State::FAILED || (state == Asked::State::EMPTY && had && !shelf.failures))
  {
    // Many add-ons say that a list is empty when they could not get it, so it is not believed at once.
    ++shelf.failures;
    shelf.retry = now + (state == Asked::State::EMPTY || shelf.failures == 2 ? SECOND_RETRY
                         : shelf.failures == 1                               ? FIRST_RETRY
                                                                             : FRESH);
    if (shelf.asked->TimedOut())
      m_resting.insert_or_assign(std::string(PluginId(url)), now + REST);
  }
  else
  {
    shelf.answered = now;
    shelf.failures = 0;
    shelf.calls = state != Asked::State::EMPTY;
    if (state == Asked::State::EMPTY)
    {
      shelf.titles.items.clear();
      Hide(shelf);
      KeepTitles(url, shelf.titles);
    }
  }
  shelf.asked.reset();
}

bool Shelves::IsDue(const Shelf& shelf) const
{
  const auto now = Clock::now();
  if (shelf.pressed)
    return true;
  if (shelf.failures)
    return now >= shelf.retry;
  // What is there when the section is opened stays while it is open.
  return !shelf.answered || shelf.renew || *shelf.answered + FRESH < m_opened;
}

void Shelves::Ask()
{
  const auto now = Clock::now();
  if (m_section.empty() || m_copies || now - m_opened < SETTLE || Playing())
    return;

  const auto* focused = Find(m_window.GetFocusedControlID());
  const size_t at = focused ? focused->slot : 1;
  size_t ahead = 0;
  auto loading = static_cast<size_t>(
      std::ranges::count_if(m_shelves, [](const auto& shelf) { return shelf->asked != nullptr; }));
  for (const auto& shelf : m_shelves)
  {
    if (loading >= MAX_LOADING)
      return;
    if (shelf->section != m_section)
      continue;
    // The next ones that can be seen: a row with nothing in it takes no place, and is not one.
    if (shelf->slot > at && !IsEmpty(*shelf) && ++ahead > ROWS_AHEAD)
      return;
    if (shelf->asked || !IsDue(*shelf))
      continue;
    const auto addon = PluginId(shelf->source.url);
    // An add-on that is asked twice at once can mix up its own answers.
    if (std::ranges::any_of(m_shelves, [&addon](const auto& other)
                            { return other->asked && PluginId(other->source.url) == addon; }))
      continue;
    const auto resting = m_resting.find(addon);
    if (resting != m_resting.end() && now < resting->second && !shelf->pressed)
    {
      shelf->failures = std::max(shelf->failures, 1);
      shelf->retry = resting->second;
      continue;
    }
    shelf->asked = std::make_unique<Asked>(shelf->source.url);
    ++loading;
  }
}

bool Shelves::IsEmpty(const Shelf& shelf)
{
  return (shelf.answered || shelf.copied) && shelf.titles.items.empty() && !shelf.pressed &&
         !shelf.failures && !shelf.calls;
}

std::string Shelves::StateOf(const Shelf& shelf) const
{
  if (!shelf.titles.items.empty())
    return "ready";
  if (shelf.pressed)
    return "again";
  if (shelf.failures)
    return "failed";
  if (shelf.calls)
    return "calls";
  if (IsEmpty(shelf))
  {
    // A row with nothing in it now takes no place, as long as the section has something else.
    const bool alone = std::ranges::none_of(
        m_shelves, [&shelf](const auto& other)
        { return other->section == shelf.section && (!IsEmpty(*other) || other->slot < shelf.slot); });
    return alone ? "empty" : "hidden";
  }
  if (!shelf.asked)
    return "waiting";
  return shelf.asked->GetState() == Asked::State::SLOW ? "slow" : "loading";
}

void Shelves::SetStates()
{
  for (const auto& shelf : m_shelves)
  {
    const std::string state = StateOf(*shelf);
    if (state == shelf->state && shelf->titles.look == shelf->look)
      continue;
    shelf->state = state;
    shelf->look = shelf->titles.look;
    const std::string name = "Hades.Home." + shelf->section + "." + std::to_string(shelf->slot) + ".";
    int message = 0;
    int action = 0;
    if (state == "slow")
      message = 66009;
    else if (state == "failed" || state == "again")
    {
      message = 65950;
      action = state == "again" ? 65951 : 66015;
    }
    else if (state == "calls")
    {
      message = 65952;
      action = 65953;
    }
    else if (state == "empty")
    {
      message = 66011;
      action = 66015;
    }
    Set(name + "Look", std::string(LookName(shelf->titles.look)));
    Set(name + "State", state);
    Set(name + "Message", message ? Text(message) : "");
    Set(name + "Action", action ? Text(action) : "");
  }
}

bool Shelves::Press(int control)
{
  auto* shelf = Find(control);
  if (!shelf || control != Id(shelf->section, shelf->slot, PART_BUTTON))
    return false;
  if (shelf->calls)
  {
    CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(
        WINDOW_VIDEO_NAV, std::vector<std::string>{shelf->source.url, "return"});
  }
  else
  {
    shelf->pressed = true;
    SetStates();
  }
  return true;
}

std::string Shelves::FocusedKey() const
{
  const auto* shelf = Find(m_window.GetFocusedControlID());
  return shelf ? shelf->source.key : std::string{};
}

bool Shelves::KeepFocus(int control)
{
  // The row can be gone, with all the others of its section too: only without any is it as ever.
  if (m_shelves.empty() || !IsOfRow(control))
    return false;
  if (!m_focus)
    m_focusFrames = FOCUS_FRAMES;
  m_focus = control;
  return true;
}

// The skin shows a list, or its button, on the pass after its state changes. The focus stays in its
// row, or goes to the nearest one.
void Shelves::Focus()
{
  // The button is in a group, and in a hidden group it still believes that it can be seen.
  if (const int focused = m_window.GetFocusedControlID();
      !m_focus && IsOfRow(focused) && !m_window.GetFirstFocusableControl(focused))
    KeepFocus(focused);
  if (!m_focus)
    return;
  const int row = m_focus / 10;
  const auto distance = [row](const Shelf* shelf)
  { return std::abs(Id(shelf->section, shelf->slot, 0) / 10 - row); };
  std::vector<const Shelf*> near;
  for (const auto& shelf : m_shelves)
    if (Id(shelf->section, 0, 0) / 1000 == m_focus / 1000)
      near.push_back(shelf.get());
  std::ranges::stable_sort(near, {}, distance);
  int next = 0;
  for (const auto* shelf : near)
  {
    for (int part = 1; part <= PART_BUTTON && !next; ++part)
      if (m_window.GetFirstFocusableControl(Id(shelf->section, shelf->slot, part)))
        next = Id(shelf->section, shelf->slot, part);
    if (next || m_focusFrames > 1)
      break; // the others only when there is nothing in this one
  }
  if (!next && --m_focusFrames > 0)
    return;
  m_focus = 0;
  CGUIMessage focus(GUI_MSG_SETFOCUS, m_window.GetID(), next ? next : ID_MENU);
  m_window.OnMessage(focus);
}

void Shelves::Update()
{
  if (m_shelves.empty() && !m_away)
    return;
  if (ActiveProfile() != m_profile)
  {
    Clear();
    return;
  }
  if ((m_away && m_away->Changed()) ||
      std::ranges::any_of(m_shelves, [](const auto& shelf) { return shelf->watch->Changed(); }))
    Load(m_profile);

  TakeCopies();
  auto section = OpenSection();
  if (section != m_section)
  {
    m_section = std::move(section);
    m_opened = Clock::now();
  }
  for (const auto& shelf : m_shelves)
  {
    if (shelf->asked)
      TakeAnswer(*shelf);
    if (!shelf->list && !shelf->titles.items.empty() && shelf->section == m_section)
      Show(*shelf);
  }
  Ask();
  SetStates();
  Focus();
}
} // namespace KODI::HOME
