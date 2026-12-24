/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "FileItemList.h"
#include "GUIPassword.h"
#include "NextUp.h"
#include "Parts.h"
#include "PlayListPlayer.h"
#include "ServiceBroker.h"
#include "TextureCache.h"
#include "Util.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPowerHandling.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "favourites/FavouritesService.h"
#include "favourites/FavouritesURL.h"
#include "filesystem/Directory.h"
#include "filesystem/File.h"
#include "guilib/GUIBaseContainer.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIControlGroup.h"
#include "guilib/GUITextLayout.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "guilib/Texture.h"
#include "imagefiles/ImageFileURL.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "jobs/JobManager.h"
#include "messaging/ApplicationMessenger.h"
#include "pictures/Picture.h"
#include "playlists/PlayList.h"
#include "profiles/ProfileManager.h"
#include "resources/LocalizeStrings.h"
#include "settings/SettingsComponent.h"
#include "utils/JSONVariantWriter.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoTag.h"
#include "video/VideoThumbLoader.h"
#include "video/guilib/VideoGUIUtils.h"
#include "windows/HomeSources.h"

#include <algorithm>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

/*!
 * What there is to watch, for a phone. No add-on is run because a phone looks: what is told is the library of Kodi, the
 * favourites, and what the rows of Home already had on the TV, of add-ons too. Everything has a number that is given
 * here, and only what was told has one: a phone never says a path.
 */
namespace HADESWEB::PARTS
{
namespace
{
constexpr int MOST_ROWS = 24;
constexpr int MOST_IN_A_ROW = 40;
constexpr size_t MOST_KNOWN = 6000;
constexpr size_t MOST_PROPOSALS = 10;
constexpr size_t MOST_OF_A_PHONE = 3;

std::shared_ptr<CApplicationPlayer> Player()
{
  return CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
}

// ---- the numbers

using Item = std::shared_ptr<CFileItem>;
std::unordered_map<std::string, int> g_numbers;
std::map<int, Item> g_items;
int g_last = 0;

//! The same film is the same in every list: those of the library give it other paths
std::string NameOf(const CFileItem& item)
{
  const auto* tag = item.HasVideoInfoTag() ? item.GetVideoInfoTag() : nullptr;
  return tag && tag->m_iDbId > 0 && !tag->m_type.empty() ? StringUtils::Format("{}/{}", tag->m_type, tag->m_iDbId) : item.GetPath();
}

int Number(const Item& item)
{
  const std::string name = NameOf(*item);
  if (const auto it = g_numbers.find(name); it != g_numbers.end())
  {
    g_items[it->second] = item;
    return it->second;
  }
  // (the oldest are forgotten: whoever still has one is told that it is not there, and asks again)
  while (g_items.size() >= MOST_KNOWN)
  {
    g_numbers.erase(NameOf(*g_items.begin()->second));
    g_items.erase(g_items.begin());
  }
  g_items[++g_last] = item;
  g_numbers[name] = g_last;
  return g_last;
}

//! What is being watched. It is told without a number: with one it would take the place of the same film in the lists
Item Playing()
{
  return Player()->IsPlaying() ? std::make_shared<CFileItem>(g_application.CurrentFileItem()) : nullptr;
}

Item Of(int number)
{
  const auto it = g_items.find(number);
  return it == g_items.end() ? nullptr : it->second;
}

// ---- what is said of one

std::string Art(const CFileItem& item, bool wide)
{
  static const std::vector<std::string> TALL{"poster", "tvshow.poster", "season.poster", "album.thumb", "thumb", "icon"};
  static const std::vector<std::string> WIDE{"landscape", "tvshow.landscape", "fanart", "tvshow.fanart", "thumb", "poster", "icon"};
  // (that of an episode is of itself; the others would be the same for all those of its series)
  static const std::vector<std::string> EPISODE{"thumb", "tvshow.landscape", "tvshow.fanart", "tvshow.poster", "icon"};
  const bool episode = item.HasVideoInfoTag() && item.GetVideoInfoTag()->m_type == MediaTypeEpisode;
  for (const auto& kind : !wide ? TALL : episode ? EPISODE : WIDE)
    if (const std::string art = item.GetArt(kind); !art.empty() && !StringUtils::StartsWith(art, "Default"))
      return art;
  return "";
}

// ---- their pictures

// What Kodi keeps of a poster is 720 tall, and a phone shows it from side to side, up to 1200 dots
constexpr uint32_t SMALL_COVER = 480;
constexpr uint32_t COVER = 1080;

//! The original of what plays, or empty until it is here
struct Cover
{
  std::string of; //!< PictureName()
  Bytes image;
};
Cover g_cover;

Bytes Jpeg(CTexture& texture, uint32_t width)
{
  uint32_t w = width, h = width * 3 / 2;
  uint8_t* data = nullptr;
  size_t size = 0;
  const bool made = CPicture::ResizeTexture("cover.jpg", &texture, w, h, data, size);
  const std::unique_ptr<uint8_t[]> owned(data);
  return made ? Bytes(data, data + size) : Bytes();
}

/*!
 * \brief The file that Kodi keeps of a picture, on a thread that may wait for the disk
 *
 * One that it does not have yet comes from wherever it is, which can take as long as a server in the Internet wants: that is
 * done apart, once for all who ask, and whoever asks is told to come back (Result::BUSY).
 * \return the file; or none, and why
 */
std::mutex g_artLock;
std::set<std::string> g_coming;
std::map<std::string, int64_t> g_missing; //!< those that could not be had, and when that was
constexpr int64_t MISSING_MS = 5 * 60 * 1000; //!< before another try
constexpr size_t MOST_MISSING = 500;

std::string Kept(const std::string& art, Result& why)
{
  why = Result::NOTHING;
  if (art.empty())
    return "";
  const auto cache = CServiceBroker::GetTextureCache();
  bool mayBeOld = false;
  const std::string kept = cache->CheckCachedImage(art, mayBeOld);
  if (!kept.empty() && XFILE::CFile::Exists(kept))
  {
    // (as Kodi does with its own: this one now, and if the file that it is of has changed, the new one the next time)
    if (mayBeOld)
      cache->BackgroundCacheImage(art);
    return kept;
  }
  {
    const std::lock_guard lock(g_artLock);
    if (const auto it = g_missing.find(art); it != g_missing.end())
    {
      if (Clock() - it->second < MISSING_MS)
        return "";
      g_missing.erase(it);
    }
    why = Result::BUSY;
    if (!g_coming.insert(art).second)
      return "";
  }
  CServiceBroker::GetJobManager()->Submit(
      [art, cache]
      {
        const bool good = !cache->CacheImage(art).empty();
        const std::lock_guard lock(g_artLock);
        g_coming.erase(art);
        if (good)
          return;
        if (g_missing.size() >= MOST_MISSING)
          g_missing.clear();
        g_missing[art] = Clock();
      },
      CJob::PRIORITY_FETCH);
  return "";
}

//! A large one goes in parts
void Say(Bytes&& image, const CAnswer& answer)
{
  if (image.size() <= CChannel::MOST_PACKET - 256)
    return answer.Picture(std::move(image));
  answer.Data(std::string(image.begin(), image.end()));
}

std::string Title(const CFileItem& item)
{
  if (const CVideoInfoTag* tag = item.HasVideoInfoTag() ? item.GetVideoInfoTag() : nullptr; tag && !tag->m_strTitle.empty())
    return tag->m_strTitle;
  return LabelOf(item);
}

//! What the library or an add-on tells of it, without the marks of the skins, and no longer than a phone reads
std::string Story(std::string text)
{
  constexpr size_t MOST = 1500;
  CGUITextLayout::Filter(text);
  std::ranges::replace_if(text, [](unsigned char c) { return c < 0x20 || c == 0x7f; }, ' ');
  if (text.size() > MOST)
  {
    text.resize(std::min(text.rfind(' ', MOST), MOST));
    while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80)
      text.pop_back(); // not in the middle of a letter
    text += "\xE2\x80\xA6";
  }
  StringUtils::Trim(text);
  return text;
}

CVariant About(const Item& item)
{
  CVariant out(CVariant::VariantTypeObject);
  out["t"] = Title(*item);
  if (item->IsFolder())
    out["dir"] = true;
  if (!PictureName(*item).empty())
    out["art"] = true;
  if (item->HasVideoInfoTag())
  {
    const CVideoInfoTag& tag = *item->GetVideoInfoTag();
    if (!tag.m_strShowTitle.empty())
    {
      out["show"] = tag.m_strShowTitle;
      if (tag.m_iSeason >= 0 && tag.m_iEpisode >= 0)
        out["ep"] = StringUtils::Format("{}x{:02}", tag.m_iSeason, tag.m_iEpisode);
    }
    if (tag.HasYear())
      out["y"] = tag.GetYear();
    if (const auto resume = tag.GetResumePoint(); resume.IsPartWay() && resume.totalTimeInSeconds > 0)
    {
      out["at"] = static_cast<int>(resume.timeInSeconds);
      out["of"] = static_cast<int>(resume.totalTimeInSeconds);
    }
    else if (tag.GetPlayCount() > 0)
      out["seen"] = true;
  }
  return out;
}

CVariant Brief(const Item& item)
{
  CVariant out = About(item);
  out["id"] = Number(item);
  return out;
}

CVariant Card(const Item& item, bool numbered)
{
  CVariant out = numbered ? Brief(item) : About(item);
  if (item->HasVideoInfoTag())
  {
    const CVideoInfoTag& tag = *item->GetVideoInfoTag();
    out["plot"] = Story(tag.m_strPlot.empty() ? tag.m_strPlotOutline : tag.m_strPlot);
    out["min"] = static_cast<int>(tag.GetDuration() / 60);
    CVariant genres(CVariant::VariantTypeArray);
    for (size_t i = 0; i < std::min<size_t>(tag.m_genre.size(), 3); ++i)
      genres.push_back(tag.m_genre[i]);
    out["genres"] = std::move(genres);
    if (const float rating = tag.GetRating().rating; rating > 0)
      out["rating"] = static_cast<double>(rating);
  }
  return out;
}

// ---- the rows

struct Row
{
  std::string name;
  std::vector<Item> items;
};
//! Those of Home, as the TV had them last: a row that is not on the screen may be empty by now
std::vector<Row> g_home;
std::string g_homeProfile;

void FromHome(const CGUIControlGroup& group, std::string& label, std::vector<Row>& rows)
{
  const std::string outer = label;
  for (CGUIControl* child : group.Children())
  {
    if (child->GetControlType() == CGUIControl::GUICONTROL_LABEL)
    {
      if (const std::string text = child->GetDescription(); !text.empty())
        label = text;
    }
    else if (const auto* inside = dynamic_cast<CGUIControlGroup*>(child))
      FromHome(*inside, label, rows);
    else if (const auto* list = dynamic_cast<CGUIBaseContainer*>(child); list && static_cast<int>(rows.size()) < MOST_ROWS)
    {
      Row row{KODI::HOME::PlainText(label), {}};
      for (int i = 0; i < MOST_IN_A_ROW; ++i)
      {
        const auto item = std::dynamic_pointer_cast<CFileItem>(list->GetListItem(i, INFOFLAG_LISTITEM_ABSOLUTE));
        if (!item)
          break;
        // (what is in the library is told from there; and of the others, only what can be watched or opened)
        if (item->HasVideoInfoTag() && item->GetVideoInfoTag()->m_iDbId > 0)
          break;
        if (item->GetPath().empty() || item->IsParentFolder() || !URIUtils::IsPlugin(item->GetPath()) || Art(*item, false).empty())
          continue;
        row.items.push_back(item);
      }
      if (row.items.size() > 1 && !row.name.empty())
        rows.push_back(std::move(row));
    }
  }
  label = outer;
}

void LookAtHome()
{
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  const std::string profile = std::to_string(KODI::HOME::ActiveProfile());
  if (profile != g_homeProfile)
  {
    // (another person: nothing of what the one before had is told)
    g_home.clear();
    g_items.clear();
    g_numbers.clear();
    g_homeProfile = profile;
  }
  auto* home = manager.GetWindow(WINDOW_HOME);
  if (manager.GetActiveWindow() != WINDOW_HOME || !home)
    return;
  std::vector<Row> rows;
  std::string label;
  FromHome(*home, label, rows);
  for (Row& row : rows)
  {
    const auto it = std::ranges::find(g_home, row.name, &Row::name);
    if (it != g_home.end())
      it->items = std::move(row.items);
    else if (static_cast<int>(g_home.size()) < MOST_ROWS)
      g_home.push_back(std::move(row));
  }
}

//! Of the library of Kodi, by the rules that its own lists use
std::string Rules(const char* type, const char* field, const char* is, const std::string& value)
{
  CVariant rules(CVariant::VariantTypeObject), rule(CVariant::VariantTypeObject), values(CVariant::VariantTypeArray), all(CVariant::VariantTypeArray);
  rule["field"] = field;
  rule["operator"] = is;
  if (!value.empty())
    values.push_back(value);
  rule["value"] = std::move(values);
  all.push_back(std::move(rule));
  rules["type"] = type;
  rules["rules"]["and"] = std::move(all);
  CVariant order(CVariant::VariantTypeObject);
  order["method"] = "lastplayed";
  order["direction"] = "descending";
  if (std::string_view(field) == "inprogress")
    rules["order"] = std::move(order);
  // (no more than List() takes: two letters can be in the name of each episode of a large library, and a guest may look)
  rules["limit"] = MOST_IN_A_ROW;
  return Json(rules);
}

std::string Listed(const char* path, const std::string& rules)
{
  CURL url(path);
  url.SetOption("xsp", rules);
  return url.Get();
}

std::vector<Item> List(const std::string& path)
{
  CFileItemList items;
  std::vector<Item> out;
  if (XFILE::CDirectory::GetDirectory(path, items, "", XFILE::DIR_FLAG_DEFAULTS))
    for (int i = 0; i < items.Size() && static_cast<int>(out.size()) < MOST_IN_A_ROW; ++i)
      if (!items[i]->IsParentFolder())
        out.push_back(items[i]);
  return out;
}

constexpr const char* MOVIES = "videodb://movies/titles/";
constexpr const char* EPISODES = "videodb://tvshows/titles/-1/-1/";
constexpr const char* SHOWS = "videodb://tvshows/titles/";

//! A favourite that watches or opens something of video or music; the others do what a phone may not (a window of the
//! settings, a program)
bool MayUse(const CFavouritesURL& favourite)
{
  switch (favourite.GetAction())
  {
    case CFavouritesURL::Action::PLAY_MEDIA:
      return true;
    case CFavouritesURL::Action::ACTIVATE_WINDOW:
    {
      const int window = favourite.GetWindowID() & WINDOW_ID_MASK;
      const std::string& target = favourite.GetTarget();
      return (window == WINDOW_VIDEO_NAV || window == WINDOW_MUSIC_NAV) &&
             !StringUtils::StartsWithNoCase(target, "addons:") && !StringUtils::StartsWithNoCase(target, "file") &&
             !StringUtils::StartsWithNoCase(target, "special:") && !StringUtils::StartsWith(target, "/");
    }
    default:
      return false;
  }
}

std::vector<Item> Favourites()
{
  CFileItemList items;
  CServiceBroker::GetFavouritesService().GetAll(items);
  std::vector<Item> out;
  for (int i = 0; i < items.Size() && static_cast<int>(out.size()) < MOST_IN_A_ROW; ++i)
    if (MayUse(CFavouritesURL(items[i]->GetPath())))
      out.push_back(items[i]);
  return out;
}

void Rows(const CAnswer& answer)
{
  CServiceBroker::GetJobManager()->Submit(
      [answer]
      {
        auto rows = std::make_shared<std::vector<Row>>();
        Row going{Text(66348), List(Listed(MOVIES, Rules("movies", "inprogress", "true", "")))};
        const auto episodes = List(Listed(EPISODES, Rules("episodes", "inprogress", "true", "")));
        going.items.insert(going.items.end(), episodes.begin(), episodes.end());
        std::ranges::stable_sort(going.items, [](const Item& a, const Item& b)
                                 { return a->GetVideoInfoTag()->m_lastPlayed > b->GetVideoInfoTag()->m_lastPlayed; });
        rows->push_back(std::move(going));
        rows->push_back({Text(20386), List("videodb://recentlyaddedmovies/")});
        rows->push_back({Text(20387), List("videodb://recentlyaddedepisodes/")});
        OnApplication(
            [rows, answer]
            {
              LookAtHome();
              rows->insert(rows->begin() + 1, g_home.begin(), g_home.end());
              rows->insert(rows->begin() + 1, {Text(1036), Favourites()});
              CVariant out(CVariant::VariantTypeArray);
              for (const Row& row : *rows)
              {
                if (row.items.empty())
                  continue;
                CVariant one(CVariant::VariantTypeObject), items(CVariant::VariantTypeArray);
                for (const Item& item : row.items)
                  items.push_back(Brief(item));
                one["n"] = row.name;
                one["items"] = std::move(items);
                out.push_back(std::move(one));
              }
              answer(out);
            });
      },
      CJob::PRIORITY_NORMAL);
}

void Look(const std::string& words, const CAnswer& answer)
{
  if (words.size() < 2)
    return answer(CVariant(CVariant::VariantTypeArray));
  CServiceBroker::GetJobManager()->Submit(
      [answer, words]
      {
        auto found = std::make_shared<std::vector<Item>>();
        std::set<std::string> have;
        const auto add = [&](const std::string& path)
        {
          for (const Item& item : List(path))
            if (have.insert(NameOf(*item)).second)
              found->push_back(item);
        };
        add(Listed(MOVIES, Rules("movies", "title", "contains", words)));
        add(Listed(SHOWS, Rules("tvshows", "title", "contains", words)));
        add(Listed(EPISODES, Rules("episodes", "title", "contains", words)));
        add(Listed(MOVIES, Rules("movies", "plot", "contains", words)));
        OnApplication(
            [found, answer, words]
            {
              LookAtHome();
              for (const Row& row : g_home)
                for (const Item& item : row.items)
                  if (StringUtils::Contains(Title(*item), words))
                    found->push_back(item);
              CVariant out(CVariant::VariantTypeArray);
              std::set<int> told;
              for (const Item& item : *found)
                if (CVariant one = Brief(item); told.insert(static_cast<int>(one["id"].asInteger())).second && told.size() <= 80)
                  out.push_back(std::move(one));
              answer(out);
            });
      },
      CJob::PRIORITY_NORMAL);
}

// ---- watching it, now or next

struct Proposal
{
  int number;
  Item item;
  PhoneId from;
  std::string by;
};
std::vector<Proposal> g_proposals;
int g_lastProposal = 0;

//! What played last of the list, and its place in it
struct Played
{
  int at = -1;
  std::string name;
};
Played g_played;

//! The videos of who is signed in are behind the code of the TV, and nobody gave it there: nothing of them is told, as
//! the Home of Hades does it. (Which sources are locked, the library of Kodi knows; playing one asks for the code)
bool Locked()
{
  const auto profiles = CServiceBroker::GetSettingsComponent()->GetProfileManager();
  return profiles->GetCurrentProfile().videoLocked() && !g_passwordManager.IsMasterLockUnlocked(false);
}

KODI::PLAYLIST::CPlayList& Queue()
{
  return CServiceBroker::GetPlaylistPlayer().GetPlaylist(KODI::PLAYLIST::Id::TYPE_VIDEO);
}

/*!
 * \brief Where what comes next begins, in the list of what plays. The player forgets its place in the list when it stops,
 *        and the list stays: a film that was stopped is not what comes next
 */
int NextAt()
{
  const auto& player = CServiceBroker::GetPlaylistPlayer();
  auto& queue = Queue();
  if (player.GetCurrentPlaylist() == KODI::PLAYLIST::Id::TYPE_VIDEO && Player()->IsPlaying())
  {
    const int at = player.GetCurrentItemIdx();
    g_played = {at, at >= 0 && at < queue.size() ? NameOf(*queue[at]) : ""};
  }
  const bool there = g_played.at >= 0 && g_played.at < queue.size() && NameOf(*queue[g_played.at]) == g_played.name;
  return there ? g_played.at + 1 : 0;
}

void Play(const Item& item, bool anew, const CAnswer& answer)
{
  const auto power = CServiceBroker::GetAppComponents().GetComponent<CApplicationPowerHandling>();
  power->ResetSystemIdleTimer();
  power->ResetScreenSaver();
  power->WakeUpScreenSaverAndDPMS();
  answer(Result::DONE);
  if (item->IsFavourite())
  {
    const CFavouritesURL favourite(item->GetPath());
    if (MayUse(favourite))
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_EXECUTE_BUILT_IN, -1, -1, nullptr, favourite.GetExecString());
    return;
  }
  if (item->IsFolder())
    // (where the TV shows folders: whoever has the phone goes on from there with the arrows)
    return CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_VIDEO_NAV, {item->GetPath(), "return"});
  auto list = std::make_unique<CFileItemList>();
  const Item one = std::make_shared<CFileItem>(*item);
  one->SetStartOffset(anew ? 0 : STARTOFFSET_RESUME);
  list->Add(one);
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_MEDIA_PLAY, -1, -1, static_cast<void*>(list.release()));
}

Result Next(const Item& item)
{
  if (item->IsFolder() || item->IsFavourite())
    return Result::NOT_THAT;
  if (!Player()->IsPlaying())
    return Result::NOTHING;
  auto& queue = Queue();
  for (int i = NextAt(); i < queue.size(); ++i)
    if (NameOf(*queue[i]) == NameOf(*item))
      return Result::DONE;
  KODI::VIDEO::UTILS::QueueItem(std::make_shared<CFileItem>(*item), KODI::VIDEO::UTILS::QueuePosition::POSITION_END);
  return Result::DONE;
}

Result Propose(const Order& order, const Item& item)
{
  if (item->IsFolder() || item->IsFavourite())
    return Result::NOT_THAT;
  if (std::ranges::any_of(g_proposals, [&](const Proposal& p) { return NameOf(*p.item) == NameOf(*item); }))
    return Result::DONE;
  if (g_proposals.size() >= MOST_PROPOSALS ||
      std::ranges::count(g_proposals, order.from, &Proposal::from) >= static_cast<std::ptrdiff_t>(MOST_OF_A_PHONE))
    return Result::BUSY;
  g_proposals.push_back({++g_lastProposal, item, order.from, order.by});
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, StringUtils::Format(Text(66349), order.by), Title(*item));
  return Result::DONE;
}

int AtQueue(int number)
{
  const Item item = Of(number);
  auto& queue = Queue();
  for (int i = NextAt(); item && i < queue.size(); ++i)
    if (NameOf(*queue[i]) == NameOf(*item))
      return i;
  return -1;
}

//! A title of what comes next goes after another one, or first. What is being watched is before them, and is not touched
Result Move(const std::string& text)
{
  const auto move = ParseQueueMove(text);
  if (!move)
    return Result::NOT_THAT;
  auto& queue = Queue();
  const int first = NextAt();
  // (one without a number was never told to a phone)
  const auto number = [&queue](int i)
  {
    const auto it = g_numbers.find(NameOf(*queue[i]));
    return it == g_numbers.end() ? 0 : it->second;
  };
  std::vector<int> next;
  for (int i = first; i < queue.size(); ++i)
    next.push_back(number(i));
  const auto places = PlacesOf(*move, next, first ? number(first - 1) : 0);
  if (!places)
    return Result::NOTHING;
  // One place after another, as the list on the TV does it, so that the others keep their order: to take it out and put
  // it in again would shuffle a list that is shuffled. The windows are told once, with the last one
  const int to = first + places->second;
  for (int at = first + places->first; at != to;)
  {
    const int beside = at < to ? at + 1 : at - 1;
    if (beside == to)
      CServiceBroker::GetPlaylistPlayer().Swap(KODI::PLAYLIST::Id::TYPE_VIDEO, at, beside);
    else
      queue.Swap(at, beside);
    at = beside;
  }
  return Result::DONE;
}
} // namespace

std::string LabelOf(const CFileItem& item)
{
  // (a film that a button of the skin or a favourite plays has none: the name of its file, as on the TV)
  std::string label = KODI::HOME::PlainText(item.GetLabel().empty() ? CUtil::GetTitleFromPath(item.GetPath()) : item.GetLabel());
  if (const std::string end = URIUtils::GetExtension(item.GetPath());
      !item.IsFolder() && !end.empty() && label.size() > end.size() && StringUtils::EndsWithNoCase(label, end))
    label.resize(label.size() - end.size());
  return label;
}

std::string PictureName(const CFileItem& item)
{
  const std::string art = Art(item, false);
  return art.empty() && item.HasVideoInfoTag() && item.GetVideoInfoTag()->m_iDbId > 0 ? NameOf(item) : art;
}

void GivePicture(const CFileItem& item, bool wide, uint32_t most, const CAnswer& answer)
{
  if (PictureName(item).empty())
    return answer(Result::NOTHING);
  CServiceBroker::GetJobManager()->Submit(
      [one = std::make_shared<CFileItem>(item), wide, most, answer]
      {
        // (a list of the library comes without its pictures: whoever draws one looks for them)
        if (Art(*one, wide).empty() && one->HasVideoInfoTag() && one->GetVideoInfoTag()->m_iDbId > 0)
          CVideoThumbLoader().FillLibraryArt(*one);
        Result why = Result::NOTHING;
        const std::string kept = Kept(Art(*one, wide), why);
        if (kept.empty())
          return answer(why);
        const auto texture = CTexture::LoadFromFile(kept, most, most * 3 / 2, CAspectRatio::KEEP);
        Bytes image = texture ? Jpeg(*texture, most) : Bytes();
        image.empty() ? answer(Result::NOTHING) : Say(std::move(image), answer);
      },
      CJob::PRIORITY_NORMAL);
}

void GiveCover(const CFileItem& item, const CAnswer& answer)
{
  const std::string name = PictureName(item);
  if (g_cover.of == name && !g_cover.image.empty())
    return Say(Bytes(g_cover.image), answer);
  GivePicture(item, false, SMALL_COVER, answer);
  if (name.empty() || g_cover.of == name)
    return;
  g_cover = {name, {}};
  // (it may come from the internet and take long: nobody waits for it)
  CServiceBroker::GetJobManager()->Submit(
      [one = std::make_shared<CFileItem>(item), name]
      {
        if (Art(*one, false).empty() && one->HasVideoInfoTag() && one->GetVideoInfoTag()->m_iDbId > 0)
          CVideoThumbLoader().FillLibraryArt(*one);
        const std::string art = Art(*one, false);
        const IMAGE_FILES::CImageFileURL url(art);
        // (one that Kodi makes, from the video itself, has no original)
        if (art.empty() || url.IsSpecialImage())
          return;
        const auto texture = CTexture::LoadFromFile(url.GetTargetFile(), COVER, COVER * 3 / 2, CAspectRatio::KEEP);
        if (!texture || texture->GetOrientation() || texture->GetWidth() <= SMALL_COVER)
          return;
        if (Bytes image = Jpeg(*texture, COVER); !image.empty() && image.size() <= CChannel::MOST_DATA)
          OnApplication(
              [name, image = std::move(image)]() mutable
              {
                if (g_cover.of == name)
                  g_cover.image = std::move(image);
              });
      },
      CJob::PRIORITY_LOW);
}

std::string CoverName(const CFileItem& item)
{
  const std::string name = PictureName(item);
  if (name.empty())
    return "";
  return StringUtils::Format("{:x}{}", std::hash<std::string>{}(name), g_cover.of == name && !g_cover.image.empty() ? "+" : "");
}

void Library(const Order& order, const CAnswer& answer)
{
  if (Locked())
    return order.op == Op::ROWS || order.op == Op::FIND ? answer(CVariant(CVariant::VariantTypeArray)) : answer(Result::NOTHING);
  switch (order.op)
  {
    case Op::ROWS:
      return Rows(answer);
    case Op::FIND:
      return Look(order.text, answer);
    case Op::FIND_THERE:
    {
      // (in the add-ons that the profile chose for the search of Hades, on the TV)
      const int profile = KODI::HOME::ActiveProfile();
      const auto config = profile < 0 ? std::nullopt : KODI::HOME::ReadConfig(profile);
      auto sources = config ? KODI::HOME::SearchSources(*config) : std::vector<KODI::HOME::Source>();
      answer(sources.empty() || order.text.empty() ? Result::NOTHING : Result::DONE);
      if (!sources.empty() && !order.text.empty())
        KODI::HOME::Search(profile, std::move(sources), order.text);
      return;
    }
    case Op::PROPOSAL:
    {
      const auto it = std::ranges::find(g_proposals, std::abs(order.number), &Proposal::number);
      if (it == g_proposals.end())
        return answer(Result::NOTHING);
      const Item item = it->item;
      const Result result = order.number > 0 ? Next(item) : Result::DONE;
      if (result == Result::DONE)
        g_proposals.erase(it);
      return answer(result);
    }
    case Op::QUEUE_MOVE:
      return answer(Move(order.text));
    default:
      break;
  }
  // (the rule of each order says which ones may be of what plays)
  const Item item = order.number ? Of(order.number) : Playing();
  if (!item)
    return answer(Result::NOTHING);
  switch (order.op)
  {
    case Op::ART:
      return GivePicture(*item, true, 720, answer);
    case Op::CARD:
      return answer(Card(item, order.number != 0));
    case Op::CARD_ART:
      return GivePicture(*item, true, 1080, answer);
    case Op::PLAY:
    case Op::PLAY_ANEW:
      return Play(item, order.op == Op::PLAY_ANEW, answer);
    case Op::NEXT:
      return answer(order.level < Level::REMOTE ? Propose(order, item) : Next(item));
    case Op::QUEUE_OUT:
    {
      const int at = AtQueue(order.number);
      if (at >= 0)
        CServiceBroker::GetPlaylistPlayer().Remove(KODI::PLAYLIST::Id::TYPE_VIDEO, at);
      return answer(at >= 0 ? Result::DONE : Result::NOTHING);
    }
    case Op::QUEUE_PLAY:
    {
      const int at = AtQueue(order.number);
      answer(at >= 0 ? Result::DONE : Result::NOTHING);
      if (at >= 0)
      {
        auto& player = CServiceBroker::GetPlaylistPlayer();
        player.SetCurrentPlaylist(KODI::PLAYLIST::Id::TYPE_VIDEO);
        player.PlayItemIdx(at);
      }
      return;
    }
    default:
      return;
  }
}

void TellLibrary(const Tell& tell)
{
  LookAtHome();
  CVariant next(CVariant::VariantTypeObject), items(CVariant::VariantTypeArray), asks(CVariant::VariantTypeArray);
  if (!Locked())
  {
    auto& queue = Queue();
    for (int i = NextAt(); i < queue.size() && static_cast<int>(items.size()) < MOST_IN_A_ROW; ++i)
      items.push_back(Brief(queue[i]));
    for (const Proposal& p : g_proposals)
    {
      CVariant one = Brief(p.item);
      one["n"] = p.number;
      one["by"] = p.by;
      asks.push_back(std::move(one));
    }
  }
  next["items"] = std::move(items);
  next["asks"] = std::move(asks);
  tell("next", Level::GUEST, next);
}

void StopLibrary()
{
  g_home.clear();
  g_items.clear();
  g_numbers.clear();
  g_proposals.clear();
  g_played = {};
}

} // namespace HADESWEB::PARTS
