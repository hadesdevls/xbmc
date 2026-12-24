/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "Live.h"
#include "Parts.h"
#include "ServiceBroker.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/VideoRenderers/HadesScopesService.h"
#include "cores/VideoPlayer/VideoRenderers/UpscalerChoice.h"
#include "filesystem/File.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "jobs/JobManager.h"
#include "messaging/ApplicationMessenger.h"
#include "pictures/Picture.h"
#include "settings/HadesProfileCompare.h"
#include "settings/HadesProfilesKodi.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "threads/Timer.h"
#include "utils/Base64.h"
#include "utils/JSONVariantParser.h"
#include "utils/PlayerInfoPublishing.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"
#ifdef HAVE_DVBRIDGE
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#endif
#ifdef HAVE_GBM
#include "utils/DisplayInfo.h"
#include "windowing/gbm/WinSystemGbm.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

using namespace std::chrono_literals;
using namespace KODI::SETTINGS::PROFILES;

namespace HADESWEB::PARTS
{
namespace
{
constexpr int64_t METERS_LEFT_MS = 4000; //!< nobody asked for this long: the analyser closes
constexpr int64_t ORIGINAL_LEFT_MS = 5000; //!< a finger that holds it says so every two seconds

std::shared_ptr<CApplicationPlayer> Player()
{
  return CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
}

unsigned int Video()
{
#ifdef HAVE_DVBRIDGE
  return Player()->IsPlayingVideo() ? DVBRIDGE::VideoNumber() : 0;
#else
  return 0;
#endif
}

COMPARE::Route RouteNow()
{
#ifdef HAVE_DVBRIDGE
  if (Player()->IsPlayingVideo())
    return DVBRIDGE::PictureProfileRoute();
#endif
  return COMPARE::Route::UNKNOWN;
}

//! HDR that Kodi itself draws in SDR: none of these controls reaches it, nor does it go out as it is
bool TurnedByKodi()
{
  VideoStreamInfo info;
  Player()->GetVideoStreamInfo(CURRENT_STREAM, info);
  const auto* window = CServiceBroker::GetWinSystem();
  return info.hdrType != StreamHdrType::HDR_TYPE_NONE && !window->HasCaptureFramebuffer() &&
         window->GetEotf() == KODI::UTILS::Eotf::TRADITIONAL_SDR;
}

/*!
 * Whether a setting can change the picture of this film: what its way out reads (COMPARE::Reaches()), but for what the
 * film itself leaves out: the bands are of SDR, the 4:3 of 4:3, a sharpness of its own goes before that of a profile,
 * and of the upscalers it has the one of its kind
 */
bool ReachesFilm(COMPARE::Route route, const std::string& id, Kind kind)
{
  if (!COMPARE::Reaches(route, id))
    return false;
  if (!Player()->IsPlayingVideo())
    return true;
  if (id == CSettings::SETTING_VIDEOSCREEN_HADESDEBAND)
    return kind == Kind::SDR;
  // (3.0: what Hades draws as it is and is not SDR goes out as it is; and HDR10+ and HLG say the light of each scene, or
  // have none of the film)
  if (id.starts_with("videoscreen.hadessat") || id.starts_with("videoscreen.hadeshue"))
    return kind == Kind::SDR || route != COMPARE::Route::AS_IT_IS;
  if (id.starts_with("videoscreen.hadesscene") || id == CSettings::SETTING_VIDEOSCREEN_HADESFILMPEAK ||
      id == CSettings::SETTING_VIDEOSCREEN_HADESBURNTSUBS)
    return kind == Kind::HDR10;
  const CVideoSettings own = Player()->GetVideoSettings();
  if (id == CSettings::SETTING_VIDEOSCREEN_HADESSHARPNESS)
    return !(own.m_Sharpness > 0.0f);
  using KODI::UPSCALER::From;
  static const std::map<std::string, From> UPSCALERS = {{CSettings::SETTING_VIDEOPLAYER_HADESUPSCALERHD, From::HD},
                                                        {CSettings::SETTING_VIDEOPLAYER_HADESUPSCALERSD, From::SD},
                                                        {CSettings::SETTING_VIDEOPLAYER_HADESUPSCALERANIME, From::ANIME},
                                                        {CSettings::SETTING_VIDEOPLAYER_HADESUPSCALERFAST, From::FAST}};
  if (const auto upscaler = UPSCALERS.find(id); upscaler != UPSCALERS.end())
  {
    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    const auto now = [&settings](const char* of) { return Override(of, Video()).value_or(settings->GetInt(of)); };
    CDataCacheCore& cache = CServiceBroker::GetDataCacheCore();
    return KODI::UPSCALER::IsFor(upscaler->second, KODI::UPSCALER::SettingsBy(now), cache.GetVideoWidth(),
                                 cache.GetVideoHeight(),
                                 KODI::UPSCALER::PlayingAnimation().load(std::memory_order_relaxed), cache.GetVideoFps());
  }
  if (id != CSettings::SETTING_VIDEOPLAYER_STRETCH43)
    return true;
  VideoStreamInfo info;
  Player()->GetVideoStreamInfo(CURRENT_STREAM, info);
  // (as CBaseRenderer::SetViewMode() tells one)
  return own.m_ViewMode == ViewModeNormal && info.videoAspectRatio > 0.0f && info.videoAspectRatio < 8.f / (3.f * std::sqrt(3.f));
}

const char* NameOf(COMPARE::Route route)
{
  switch (route)
  {
    case COMPARE::Route::AS_IT_IS:
      return TurnedByKodi() ? "kodi" : "asis";
    case COMPARE::Route::HDR_TUNNEL:
      return "asis";
    case COMPARE::Route::DV_STANDARD:
      return "dvtv";
    case COMPARE::Route::DV_LOW_LATENCY:
      return "dvll";
    case COMPARE::Route::DV_AS_HDR10:
      return "dvhdr10";
    case COMPARE::Route::DV_AS_SDR:
      return "dvsdr";
    case COMPARE::Route::HDR10_ADAPTED:
      return "hdr10";
    case COMPARE::Route::HDR_AS_SDR:
      return "hdrsdr";
    default:
      return "";
  }
}

//! How the film goes out, for the page. While Kodi goes to another place of it there is no picture to know it by: it is as
//! it was
const char* WayOut()
{
  static unsigned int of = 0;
  static const char* way = "";
  const unsigned int video = Video();
  if (const char* now = NameOf(RouteNow()); *now || video != of)
    way = now;
  of = video;
  return way;
}

// ---------------------------------------------------------------------------------- what is tried in this film

std::array<std::vector<Set>, 2> g_sides; //!< two tries beside each other
int g_side = 0;
int64_t g_held = 0; //!< the original is on the TV until then, unless it is asked for again
int g_changes = 0; //!< the profiles, or what is tried, are others

void Watch();

std::string Whole(const std::vector<Profile>& profiles)
{
  return Serialize(profiles);
}

Result Try(const std::vector<Set>& values, bool remember)
{
  if (!TRIAL::State().can)
    return Result::NOTHING;
  std::vector<std::pair<Set, std::optional<int>>> before;
  const auto now = TRIAL::State().values;
  for (const Set& set : values)
  {
    const auto it = std::ranges::find_if(now, [&set](const Set& one) { return one.setting == set.setting; });
    before.emplace_back(set, it != now.end() ? std::optional(it->value) : TRIAL::Own(set.setting));
  }
  if (!TRIAL::Put(values))
    return Result::NOT_THAT;
  ++g_changes;
  if (!remember)
    return Result::DONE;
  std::vector<Change> did;
  for (const auto& [set, was] : before)
    if (was)
      did.push_back({0, true, set.setting, std::to_string(*was), std::to_string(set.value)});
  if (did.size() == 1)
    History().Did(std::move(did.front()), Clock());
  else
    History().DidTogether(std::move(did), Clock());
  return Result::DONE;
}

Result TryOne(const std::string& id, int value, bool remember)
{
  std::vector<Set> one(1);
  one.front().setting = id;
  one.front().value = value;
  return Try(one, remember);
}

std::optional<int> Whole(const std::string& text)
{
  if (text.empty() || text.size() > 9 || text.find_first_not_of("0123456789", text[0] == '-' ? 1 : 0) != std::string::npos ||
      text == "-")
    return std::nullopt;
  return std::stoi(text);
}

//! "id=value;id=value...", each of them once
Result TryMany(const std::string& text)
{
  std::vector<Set> values;
  for (const std::string& one : StringUtils::Split(text, ';'))
  {
    const size_t at = one.find('=');
    const auto value = at == std::string::npos ? std::nullopt : Whole(one.substr(at + 1));
    Set set;
    set.setting = one.substr(0, at);
    if (!value || !IsProfileSetting(set.setting) || std::ranges::find(values, set.setting, &Set::setting) != values.end())
      return Result::NOT_THAT;
    set.value = *value;
    values.push_back(std::move(set));
  }
  return Try(values, true);
}

void EndTrial(const char* why)
{
  TRIAL::End(why);
  History().ForgetTried();
  g_sides = {};
  g_side = 0;
  g_held = 0;
  ++g_changes;
}

//! The other of the two tries: what the first had is kept for when it is the turn of it again
Result Side(int side)
{
  const auto state = TRIAL::State();
  if (!state.can)
    return Result::NOTHING;
  if (side == g_side)
    return Result::DONE;
  g_sides[static_cast<size_t>(g_side)] = state.values;
  std::vector<Set> to = g_sides[static_cast<size_t>(side)];
  for (const Set& set : state.values)
    if (std::ranges::find(to, set.setting, &Set::setting) == to.end())
      if (const auto own = TRIAL::Own(set.setting))
        to.push_back({set.setting, *own});
  if (!to.empty() && !TRIAL::Put(to))
    return Result::NOTHING;
  g_side = side;
  // (what was changed in the other one is not undone in this one)
  History().ForgetTried();
  ++g_changes;
  return Result::DONE;
}

void Save(const Order& order, const CAnswer& answer)
{
  const auto said = [&answer](TRIAL::Kept kept)
  {
    if (kept == TRIAL::Kept::YES)
    {
      History().ForgetTried();
      g_sides = {};
      g_side = 0;
      ++g_changes;
    }
    answer(kept == TRIAL::Kept::YES    ? Result::DONE
           : kept == TRIAL::Kept::NAME ? Result::NOT_THAT
           : kept == TRIAL::Kept::FULL ? Result::BUSY
                                       : Result::NOTHING);
  };
  if (order.name != "profile" && order.name != "new" && order.name != "all")
    return answer(Result::NOT_THAT);
  // (a curve that is being drawn is kept first: what is saved names one that is there)
  if (const Result kept = KeepTriedCurve(); kept != Result::DONE)
    return answer(kept);
  if (order.name != "all")
  {
    const std::string before = Whole(LIST::All());
    said(order.name == "new" ? TRIAL::KeepAsNew(CleanName(order.text, MAX_NAME)) : TRIAL::KeepInProfile());
    if (const std::string after = Whole(LIST::All()); after != before)
      History().Did({0, false, PROFILES_CHANGED, before, after}, Clock());
    return;
  }
  // for every film: the settings themselves
  std::vector<std::pair<std::string, std::string>> values;
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  for (const Set& set : TRIAL::State().values)
  {
    const auto setting = settings->GetSetting(set.setting);
    values.emplace_back(set.setting, setting && setting->GetType() == SettingType::Boolean ? (set.value ? "true" : "false")
                                                                                          : std::to_string(set.value));
  }
  const Result can = values.empty() ? Result::NOTHING : CheckSettings(values);
  answer(can);
  if (can != Result::DONE)
    return;
  EndTrial("kept in the settings");
  PutSettings(values, true);
#ifdef HAVE_DVBRIDGE
  DVBRIDGE::PictureProfileChanged();
#endif
}

Result Original(bool held)
{
  if (held)
    g_held = Clock() + ORIGINAL_LEFT_MS;
  else if (!g_held)
    return Result::DONE;
  else
    g_held = 0;
  Watch();
  return TRIAL::Hold(held) || !held ? Result::DONE : Result::NOTHING;
}

// ---------------------------------------------------------------------------------- the profiles and their rules

CVariant Told(const Profile& p)
{
  CVariant out(CVariant::VariantTypeObject);
  out["n"] = p.name;
  out["f"] = KeyOf(p.format).key;
  out["fn"] = LIST::NameOf(p.format);
  if (!p.peak.any)
  {
    CVariant peak(CVariant::VariantTypeArray);
    peak.push_back(p.peak.above);
    peak.push_back(p.peak.upTo);
    out["p"] = std::move(peak);
    out["pn"] = LIST::NameOf(p.peak);
  }
  if (!p.display.any)
    out["dn"] = LIST::NameOf(p.display);
  if (const std::string video = LIST::NameOf(p.video); !video.empty())
  {
    out["vn"] = video;
    CVariant v(CVariant::VariantTypeObject);
    v["w"] = p.video.width;
    v["h"] = p.video.height;
    v["r"] = p.video.milliFps;
    v["s"] = static_cast<int>(p.video.scan);
    v["e"] = static_cast<int>(p.video.views);
    out["v"] = std::move(v);
  }
  CVariant sets(CVariant::VariantTypeArray);
  for (const Set& set : p.sets)
  {
    CVariant one(CVariant::VariantTypeArray);
    one.push_back(set.setting);
    one.push_back(set.value);
    one.push_back(LIST::SettingName(set.setting));
    one.push_back(LIST::ValueName(set));
    sets.push_back(std::move(one));
  }
  out["s"] = std::move(sets);
  return out;
}

CVariant Profiles()
{
  CVariant out(CVariant::VariantTypeObject), list(CVariant::VariantTypeArray), formats(CVariant::VariantTypeArray),
      controls(CVariant::VariantTypeArray);
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  out["on"] = settings->GetSetting(SETTING_ON) && settings->GetBool(SETTING_ON);
  for (const Profile& p : LIST::All())
    list.push_back(Told(p));
  out["list"] = std::move(list);
  out["most"] = static_cast<int>(MAX_PROFILES);
  for (const FormatKey& f : Formats())
  {
    CVariant one(CVariant::VariantTypeArray);
    one.push_back(f.key);
    one.push_back(LIST::NameOf(f.format));
    formats.push_back(std::move(one));
  }
  out["formats"] = std::move(formats);
  CVariant rates(CVariant::VariantTypeArray);
  for (const int rate : PLAYBACK_RATES)
    if (rate)
      rates.push_back(rate);
  out["rates"] = std::move(rates);
  const auto route = RouteNow();
  const auto tried = TRIAL::State().values;
  const auto decision = DecisionOf(Video());
  const auto facts = LIST::PlayingFacts();
  for (const std::string& id : KODI::SETTINGS::PROFILES::Settings())
  {
    CVariant one = ControlTold(id);
    if (!one.isObject())
      continue;
    // (what it is in this film, where that comes from, and whether it can change anything in it)
    one["own"] = TRIAL::Own(id).value_or(0);
    const auto t = std::ranges::find(tried, id, &Set::setting);
    const bool ofProfile = decision && std::ranges::find(decision->applied, id, &Applied::setting) != decision->applied.end();
    one["use"] = t != tried.end() ? t->value : TRIAL::Own(id).value_or(0);
    one["from"] = t != tried.end() ? "try" : ofProfile ? "profile" : one["v"] == one["d"] ? "normal" : "set";
    one["here"] = ReachesFilm(route, id, facts ? facts->kind : Kind::HDR10);
    controls.push_back(std::move(one));
  }
  // (two of them can go by the same name: on the TV, what each is under tells them apart)
  std::map<std::string, int> names;
  for (auto one = controls.begin_array(); one != controls.end_array(); ++one)
    ++names[(*one)["n"].asString()];
  for (auto one = controls.begin_array(); one != controls.end_array(); ++one)
    if (const auto setting = settings->GetSetting((*one)["id"].asString()); setting && names[(*one)["n"].asString()] > 1)
      if (const std::string above = SettingName(setting->GetParent()); above != setting->GetParent())
        (*one)["n"] = above + ": " + (*one)["n"].asString();
  out["controls"] = std::move(controls);
  if (facts && Player()->IsPlayingVideo())
  {
    CVariant film(CVariant::VariantTypeObject);
    film["peak"] = facts->peak;
    film["w"] = facts->video.width;
    film["h"] = facts->video.height;
    film["r"] = facts->video.milliFps;
    film["s"] = static_cast<int>(facts->video.scan);
    film["f"] = facts->kind == Kind::HDR10       ? "hdr10"
                : facts->kind == Kind::HDR10PLUS ? "hdr10plus"
                : facts->kind == Kind::HLG       ? "hlg"
                : facts->kind == Kind::DV5       ? "dv5"
                : facts->kind == Kind::DV7       ? "dv7"
                : facts->kind == Kind::DV8       ? "dv8"
                : facts->kind == Kind::DV_OTHER  ? "dv"
                                                 : "sdr";
    if (!facts->display.any)
      film["dn"] = LIST::NameOf(facts->display);
    out["film"] = std::move(film);
  }
  return out;
}

//! Another list of profiles, that can be undone
Result Replace(const std::vector<Profile>& profiles)
{
  const std::string before = Whole(LIST::All());
  if (!LIST::Replace(profiles))
    return Result::NOT_THAT;
  History().Did({0, false, PROFILES_CHANGED, before, Whole(LIST::All())}, Clock());
  ++g_changes;
  return Result::DONE;
}

//! A profile as the page writes it: only what this knows of it is read, and every part has to be good
std::optional<Profile> Read(const std::string& text, const Profile& before)
{
  CVariant in;
  if (!CJSONVariantParser::Parse(text, in) || !in.isObject())
    return std::nullopt;
  const auto number = [](const CVariant& v, int most) -> std::optional<int>
  {
    const int64_t n = v.asInteger(-1);
    return v.isInteger() || v.isUnsignedInteger() ? (n >= 0 && n <= most ? std::optional(static_cast<int>(n)) : std::nullopt)
                                                  : std::nullopt;
  };
  Profile p = before;
  // (a name that the TV can show, as that of a phone; the one that it has stays)
  if (const std::string name = in["n"].asString(); name != before.name)
    p.name = CleanName(name, MAX_NAME);
  if (!ValidName(p.name) || !DETAIL::Decode(DETAIL::Encode(p.name)))
    return std::nullopt;
  const auto format = std::ranges::find_if(Formats(), [&in](const FormatKey& f) { return in["f"].asString() == f.key; });
  if (format == Formats().end())
    return std::nullopt;
  p.format = format->format;
  p.peak = {};
  if (in.isMember("p"))
  {
    const auto above = number(in["p"][0], MAX_PEAK), upTo = number(in["p"][1], MAX_PEAK);
    if (in["p"].size() != 2 || !above || !upTo || (*upTo && *upTo <= *above) || (!*upTo && !*above))
      return std::nullopt;
    p.peak = {false, *above, *upTo};
  }
  // (the display: the one it had, the one that there is now, or any)
  const std::string display = in["d"].asString();
  if (display == "now")
  {
    const auto facts = LIST::PlayingFacts();
    if (!facts || facts->display.any)
      return std::nullopt;
    p.display = facts->display;
  }
  else if (display != "same")
    p.display = {};
  // (whether it is shown in 3D: as it was where the page says nothing of it)
  p.video = {.views = p.video.views};
  if (in.isMember("v"))
  {
    const auto w = number(in["v"]["w"], MAX_PIXELS), h = number(in["v"]["h"], MAX_PIXELS), r = number(in["v"]["r"], 120000),
               s = number(in["v"]["s"], 2);
    const auto e = in["v"].isMember("e") ? number(in["v"]["e"], 2) : std::optional<int>(static_cast<int>(p.video.views));
    if (!w || !h || !r || !s || !e || std::ranges::find(PLAYBACK_RATES, *r) == PLAYBACK_RATES.end())
      return std::nullopt;
    p.video = {static_cast<unsigned int>(*w), static_cast<unsigned int>(*h), *r, static_cast<Scan>(*s),
               static_cast<Views>(*e)};
  }
  p.sets.clear();
  if (!in["s"].isObject() || in["s"].size() > MAX_SETTINGS)
    return std::nullopt;
  for (auto it = in["s"].begin_map(); it != in["s"].end_map(); ++it)
  {
    Set set{it->first, static_cast<int>(it->second.asInteger())};
    if (!(it->second.isInteger() || it->second.isUnsignedInteger()) || !LIST::Valid(set))
      return std::nullopt;
    p.sets.push_back(std::move(set));
  }
  return p;
}

Result Put(const Order& order)
{
  std::vector<Profile> profiles = LIST::All();
  const auto which = Whole(order.name);
  if (!which || *which < 0 || *which > static_cast<int>(profiles.size()))
    return Result::NOT_THAT;
  if (!*which && profiles.size() >= MAX_PROFILES)
    return Result::BUSY;
  const auto p = Read(order.text, *which ? profiles[static_cast<size_t>(*which - 1)] : Profile{});
  if (!p)
    return Result::NOT_THAT;
  if (*which)
    profiles[static_cast<size_t>(*which - 1)] = *p;
  else
    profiles.push_back(*p);
  return Replace(profiles);
}

Result Move(int which)
{
  std::vector<Profile> profiles = LIST::All();
  const int from = std::abs(which) - 1, to = which > 0 ? from - 1 : from + 1;
  if (from < 0 || to < 0 || from >= static_cast<int>(profiles.size()) || to >= static_cast<int>(profiles.size()))
    return Result::NOTHING;
  std::swap(profiles[static_cast<size_t>(from)], profiles[static_cast<size_t>(to)]);
  return Replace(profiles);
}

Result Choose(int which)
{
  int current = -1;
  uint64_t generation = 0;
  std::optional<int> folder;
  const auto choices = ChoicesInUse(current, generation, folder);
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!Player()->IsPlayingVideo() || !settings->GetSetting(SETTING_ON) || !settings->GetBool(SETTING_ON))
    return Result::NOTHING;
  std::optional<Chosen> chosen;
  if (which == -2)
    chosen = Chosen{true, {}};
  else if (which >= 0)
  {
    const auto profiles = LIST::All();
    if (which >= static_cast<int>(profiles.size()))
      return Result::NOT_THAT;
    // (of those with the same name, the one of the same place among them)
    const std::string& name = profiles[static_cast<size_t>(which)].name;
    auto at = std::count_if(profiles.begin(), profiles.begin() + which, [&name](const Profile& p) { return p.name == name; });
    for (const Chosen& choice : choices)
      if (choice.name == name && (chosen = choice, at-- == 0))
        break;
    if (!chosen)
      return Result::NOT_THAT;
  }
  EndTrial("another profile was chosen");
  const bool done = ChooseForFile(chosen, generation);
#ifdef HAVE_DVBRIDGE
  DVBRIDGE::PictureProfileChanged();
#endif
  ++g_changes;
  return done ? Result::DONE : Result::NOTHING;
}

void Import(const Order& order, const CAnswer& answer)
{
  const std::string before = Whole(LIST::All());
  const std::string wrong = LIST::Import(std::string(order.Text()));
  CVariant out(CVariant::VariantTypeObject);
  out["ok"] = wrong.empty();
  if (!wrong.empty())
    out["why"] = wrong;
  else
    out["count"] = static_cast<int>(LIST::All().size());
  answer(out);
  if (wrong.empty())
    History().Did({0, false, PROFILES_CHANGED, before, Whole(LIST::All())}, Clock());
  ++g_changes;
}

// ---------------------------------------------------------------------------------- what the analyser sees

int64_t g_asked = INT64_MIN / 2; //!< for its numbers or its picture: when

struct Photo
{
  uint64_t generation{0};
  Bytes image[2];
  std::vector<uint8_t> clipped; //!< of the first one (AfarPicture::clipped)
  std::array<float, 2> rows{};
};
constexpr uint64_t PHOTOS = 0x7FFFFFF; //!< their numbers, as the page has them
constexpr size_t MOST_PHOTO = 1024 * 1024;
std::mutex g_photoLock;
std::shared_ptr<const Photo> g_photo; //!< made once for all the phones
uint64_t g_making = 0;

//! The frames of the film that were late or lost, by the second that they were in. Its light the analyser keeps itself
//! (HADES_SCOPES::FilmSeen()), whether it is this page that looks or the TV
std::map<int, int> g_lost;
std::string g_lostOf;
int g_lateSeen = 0;

void Remember()
{
  if (!HADES_SCOPES::IsOpenAfar())
    return;
  const std::string film = Player()->IsPlayingVideo() ? g_application.CurrentFile() : "";
  const auto& cache = CServiceBroker::GetDataCacheCore();
  const int late = cache.GetVideoDropped() + cache.GetVideoSkipped();
  if (film != g_lostOf)
  {
    g_lost.clear();
    g_lostOf = film;
    g_lateSeen = late;
  }
  if (late > g_lateSeen && !film.empty())
  {
    const auto seen = HADES_SCOPES::FilmSeen();
    const int at = static_cast<int>(Player()->GetTime() / 1000);
    const auto it = std::ranges::lower_bound(seen, at, {}, &HADES_SCOPES::FilmSecond::at);
    if (!seen.empty())
      g_lost[(it == seen.end() ? seen.back() : *it).at] += late - g_lateSeen;
  }
  g_lateSeen = late;
}

CVariant Past(int from)
{
  Remember();
  CVariant out(CVariant::VariantTypeObject), points(CVariant::VariantTypeArray);
  for (const HADES_SCOPES::FilmSecond& second : HADES_SCOPES::FilmSeen(from))
  {
    CVariant one(CVariant::VariantTypeArray);
    one.push_back(second.at);
    for (const float light : {second.outPeak, second.outAverage, second.inPeak, second.inAverage})
      one.push_back(light < 0 ? -1.0 : std::round(static_cast<double>(light) * 10.0) / 10.0);
    const auto lost = g_lost.find(second.at);
    one.push_back(lost == g_lost.end() ? 0 : lost->second);
    points.push_back(std::move(one));
  }
  out["p"] = std::move(points);
  out["d"] = Player()->GetTotalTime() / 1000;
  return out;
}

std::string Coded(View bytes)
{
  return Base64::Encode(reinterpret_cast<const char*>(bytes.data()), static_cast<unsigned int>(bytes.size()));
}
//! Where the bytes of a graph go: in what is told, as text (Meters()), or after it (CLive)
using PutGraph = std::function<void(CVariant& in, const char* name, View bytes)>;

CVariant Numbers(const HADES_SCOPES::Signal& signal, const HADES_SCOPES::Stats& s)
{
  CVariant out(CVariant::VariantTypeObject);
  const auto tenth = [](double v) { return std::round(v * 100.0) / 100.0; };
  const bool hdr = signal.Hdr();
  out["t"] = signal.transfer == HADES_SCOPES::Transfer::PQ ? "PQ" : signal.transfer == HADES_SCOPES::Transfer::HLG ? "HLG" : "SDR";
  using enum HADES_SCOPES::Primaries;
  out["c"] = signal.primaries == BT2020 ? "BT.2020" : signal.primaries == P3D65 ? "P3-D65" : signal.primaries == BT709 ? "BT.709" : "BT.601";
  // (where its black and its white are among its codes, 0 to 1, and for SDR the light of that white and its gamma: with
  // them the page has the light of each step of a histogram)
  CVariant scale(CVariant::VariantTypeArray);
  scale.push_back(HADES_SCOPES::CodeOfNorm(signal, 0.0) / 1023.0);
  scale.push_back(HADES_SCOPES::CodeOfNorm(signal, 1.0) / 1023.0);
  scale.push_back(signal.sdrWhite);
  scale.push_back(signal.sdrGamma);
  out["scale"] = std::move(scale);
  if (!s.valid)
    return out;
  out["peak"] = tenth(hdr ? s.peakNits : s.peakIre);
  out["p99"] = tenth(s.p99);
  out["avg"] = tenth(hdr ? s.averageNits : s.averageIre);
  out["high"] = tenth(s.highPercent);
  out["low"] = tenth(s.lowPercent);
  return out;
}

//! The light of the last pictures costs the film nothing, so it goes on while the analyser rests; one that has none of
//! them yet gets all that there are, and then only those since the time before
void LastOnes(CVariant& out, bool all, const PutGraph& put)
{
  HADES_SCOPES::AskLastPictures();
  double from = 0.0;
  std::vector<uint8_t> last;
  if (!HADES_SCOPES::TakeLastPictures(all ? HADES_SCOPES::CLastPictures::SECONDS : 1.5, from, last))
    return;
  out["last"]["s"] = from;
  put(out["last"], "f", last);
}

//! What was measured, and the graphs that are wanted
void Figures(CVariant& out, const HADES_SCOPES::Afar& afar, int which, const PutGraph& put)
{
  using namespace HADES_SCOPES;
  const Shown& s = afar.shown;
  out["state"] = s.state == State::MEASURED     ? "on"
                 : s.state == State::NO_COMPUTE ? "nogl"
                 : s.state == State::OWN_PLANE  ? "plane"
                 : s.state == State::STOPPED    ? "stop"
                                                : "wait";
  if (!s.why.empty())
    out["why"] = s.why;
  out["late"] = s.late;
  const auto& cache = CServiceBroker::GetDataCacheCore();
  out["lost"] = cache.GetVideoDropped() + cache.GetVideoSkipped();
  if (s.state != State::MEASURED)
    return;
  out["out"] = Numbers(s.output, s.outStats);
  // (of the picture, what the film has detail in that goes out as one light: only where the film was measured)
  if (s.lostPercent >= 0.0)
    out["out"]["lost"] = std::round(s.lostPercent * 10.0) / 10.0;
  if (s.hasInput)
    out["in"] = Numbers(s.input, s.inStats);
  if (s.compare == Compare::MEASURED)
    out["was"] = Numbers(s.compareSignal, s.compareStats);
  if (s.shares.valid)
  {
    CVariant film(CVariant::VariantTypeArray);
    for (const double part : s.shares.Written())
      film.push_back(part);
    out["zones"]["film"] = std::move(film);
  }
  out["pending"] = s.clippingPending;
  out["limit"] = s.limitNits;
  out["tvmaps"] = s.displayMaps && !s.lowLatency;
  out["gpu"] = std::round(s.gpuMs * 100.0) / 100.0;
  if (afar.seconds >= 0.0)
    out["sec"] = afar.seconds;
  CVariant marks(CVariant::VariantTypeArray);
  for (const Mark& mark : MarksOf(s.output))
  {
    CVariant one(CVariant::VariantTypeArray);
    one.push_back(mark.code / 1023.0);
    one.push_back(mark.text);
    marks.push_back(std::move(one));
  }
  out["marks"] = std::move(marks);
  if (s.output.Hdr() && s.limitNits > 0.0)
    out["top"] = CodeOfNits(s.output, s.limitNits) / 1023.0;
  // (what a pixel of the small picture is of the light of the display, for who points at one of them: Op::LOOK)
  CVariant small(CVariant::VariantTypeArray);
  small.push_back(s.output.Hdr() ? SMALL_WHITE : s.output.sdrWhite);
  small.push_back(s.output.Hdr() ? SMALL_KNEE : 1.0);
  small.push_back(s.output.Hdr() ? SmallTop(SmallPeakOf(s.limitNits)) : 1.0);
  out["small"] = std::move(small);
  // (... where it is in the frame, in thousandths, and how wide by its height is what is not black bars of the video)
  const double wide = static_cast<double>(s.videoX2 - s.videoX1) / std::max(1.0, static_cast<double>(s.videoY2 - s.videoY1));
  CVariant place(CVariant::VariantTypeArray);
  for (const double part : s.place)
    place.push_back(std::round(part * 1e5) / 100.0);
  place.push_back(std::round(wide * 1e4) / 1e4);
  out["at"] = std::move(place);
  if (which & 1)
  {
    put(out, "hist", afar.numbers.histogram);
    if (!afar.numbers.histogramIn.empty())
      put(out, "histin", afar.numbers.histogramIn);
    CVariant curve(CVariant::VariantTypeArray);
    for (const auto& [in, to] : afar.numbers.curve)
    {
      CVariant point(CVariant::VariantTypeArray);
      point.push_back(std::round(static_cast<double>(in) * 100.0) / 100.0);
      point.push_back(std::round(static_cast<double>(to) * 100.0) / 100.0);
      curve.push_back(std::move(point));
    }
    if (!curve.empty())
      out["curve"] = std::move(curve);
  }
  const View wave(afar.numbers.wave);
  const size_t plane = std::min(wave.size(), static_cast<size_t>(NUMBER_COLUMNS) * NUMBER_LEVELS / 2);
  if (which & 8)
    put(out, "rgb", wave.subspan(plane));
  if (which & 2)
    put(out, "wave", wave.first(plane));
  if (which & 4)
    put(out, "chart", afar.numbers.chart);
}

/*!
 * \brief The same twice a second, and only when it is asked for: what the pages of 3.0 do, of which there may be one open while
 *        Kodi starts with this (Op::METERS, and Op::LOOK below). A page of now asks for Op::LIVE
 */
CVariant Meters(int which)
{
  const PutGraph put = [](CVariant& in, const char* name, View bytes) { in[name] = Coded(bytes); };
  CVariant out(CVariant::VariantTypeObject);
  const auto has = static_cast<uint64_t>(which >> 8);
  if (which & 16)
    LastOnes(out, !has, put);
  HADES_SCOPES::Afar afar;
  const bool newer = HADES_SCOPES::TakeAfar(afar, has);
  out["g"] = static_cast<int64_t>(newer ? afar.generation & 0x7FFFFF : has);
  if (newer)
    Figures(out, afar, which, put);
  return out;
}

Bytes Jpeg(const HADES_SCOPES::SmallPicture& small)
{
  if (small.pixels.empty())
    return {};
  std::vector<uint32_t> pixels(small.pixels.size());
  std::ranges::transform(small.pixels, pixels.begin(),
                         [](uint32_t p) { return 0xFF000000u | (p & 0xFF) << 16 | (p & 0xFF00) | (p >> 16 & 0xFF); });
  uint8_t* data = nullptr;
  size_t size = 0;
  const bool made = CPicture::GetThumbnailFromSurface(reinterpret_cast<const uint8_t*>(pixels.data()), small.width, small.height,
                                                      small.width * 4, "look.jpg", data, size);
  const std::unique_ptr<uint8_t[]> owned(data);
  return made && size <= MOST_PHOTO ? Bytes(data, data + size) : Bytes();
}

//! One of the two, after its number (4 bytes, little endian), that the page says the next time
Bytes Numbered(const Photo& photo, bool before, bool marks)
{
  Bytes out;
  for (int i = 0; i < 4; ++i)
    out.push_back(static_cast<uint8_t>((photo.generation & PHOTOS) >> 8 * i));
  if (marks)
  {
    // (then whether it is known where it is at its limit, and if so, from which row to which, in parts of 65535, and
    // the cells: ClipNumbers())
    out.push_back(photo.clipped.empty() ? 0 : 1);
    if (!photo.clipped.empty())
      for (const float row : photo.rows)
      {
        const auto part = static_cast<int>(std::lround(std::clamp(row, 0.0f, 1.0f) * 65535.0f));
        out.push_back(static_cast<uint8_t>(part & 0xFF));
        out.push_back(static_cast<uint8_t>(part >> 8));
      }
    out.insert(out.end(), photo.clipped.begin(), photo.clipped.end());
  }
  out.insert(out.end(), photo.image[before].begin(), photo.image[before].end());
  return out;
}

/*!
 * \param which 1: as it is without what is being tried; the next two bits, in which size (SMALL_WIDTHS); 8: with where it
 *        is at its limit; and from the fifth bit on, which one the page has already
 */
void Look(int which, const CAnswer& answer)
{
  const auto has = static_cast<uint64_t>(which >> 4);
  const bool before = which & 1, marks = which & 8;
  HADES_SCOPES::AskPicture(static_cast<size_t>(which >> 1 & 3));
  // (in one packet, or in as many as it takes)
  const auto give = [answer](Bytes&& photo)
  {
    if (photo.size() <= CChannel::MOST_PACKET - 256)
      answer.Picture(std::move(photo));
    else
      answer.Data(std::string(photo.begin(), photo.end()));
  };
  std::shared_ptr<const Photo> photo;
  {
    const std::lock_guard lock(g_photoLock);
    photo = g_photo;
  }
  auto picture = std::make_shared<HADES_SCOPES::AfarPicture>();
  if (!HADES_SCOPES::TakePicture(*picture, photo ? photo->generation : 0) || g_making == picture->generation)
  {
    if (!photo || (photo->generation & PHOTOS) == has)
      return answer(Result::NOTHING);
    return give(Numbered(*photo, before, marks));
  }
  g_making = picture->generation;
  CServiceBroker::GetJobManager()->Submit(
      [picture, give, before, marks]
      {
        auto made = std::make_shared<Photo>();
        made->generation = picture->generation;
        made->image[0] = Jpeg(picture->now);
        made->image[1] = Jpeg(picture->before);
        made->clipped = std::move(picture->clipped);
        made->rows = picture->rows;
        {
          const std::lock_guard lock(g_photoLock);
          g_photo = made;
        }
        give(Numbered(*made, before, marks));
      },
      CJob::PRIORITY_NORMAL);
}

// ---------------------------------------------------------------------------------- the signal

#ifdef HAVE_GBM
//! Each format of HDR, whether the display says that it takes it, and what there is to say of it: a code that the page has in
//! words (f.dv.*, format.*), or none
CVariant FormatsTaken(const KODI::UTILS::CDisplayInfo& display)
{
  CVariant out(CVariant::VariantTypeArray);
  const auto add = [&out](const char* format, bool takes, const char* why = "")
  {
    CVariant one(CVariant::VariantTypeArray);
    one.push_back(format);
    one.push_back(takes);
    one.push_back(why);
    out.push_back(std::move(one));
  };
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const bool standard = display.SupportsStandardDolbyVision(), low = display.SupportsLowLatencyDolbyVision();
  const char* none = display.DolbyVisionBlockInvalid() ? "invalid"
                     : display.SupportsDolbyVision()   ? ""
                     : display.EdidMissingBlocks() || display.BaseBlockCopy() ? "edidpart"
                                                                              : "nodv";
  add("dv.std", standard,
      standard                                  ? display.SupportsStandardDolbyVision2160p60() ? "" : "rate"
      : display.SupportsLegacyDolbyVisionOnly() ? "legacy"
                                                : none);
  add("dv.ll", low,
      !low                                                                        ? none
      : !settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESDVLOWLATENCY)      ? "off"
      : standard && !settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESDVLLALWAYS) ? "std"
      : display.SupportsLowLatencyDolbyVision2160p60()                            ? ""
                                                                                  : "rate");
  if (display.SupportsHdmi14bDolbyVision())
    add("dv.old", true,
        !settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESDVHDMI14B) ? "off"
        : display.SupportsHdmi14bDolbyVision2160p60()                     ? ""
                                                                          : "rate");
  add("hdr10plus", display.SupportsHDR10Plus());
  add("hdr10", display.SupportsHDRStaticMetadataType1() && display.SupportsEOTF(KODI::UTILS::Eotf::PQ));
  add("hlg", display.SupportsHDRStaticMetadataType1() && display.SupportsEOTF(KODI::UTILS::Eotf::HLG));
  return out;
}
#endif

CVariant Signal()
{
  using namespace KODI::UTILS::PLAYERINFO;
  CVariant out(CVariant::VariantTypeObject), facts(CVariant::VariantTypeObject);
  auto* home = CServiceBroker::GetGUI()->GetWindowManager().GetWindow(WINDOW_HOME);
  if (!home)
    return out;
  // (the same details as the player information, that are only made while somebody reads them)
  home->SetPlayerInfoRequest(std::string(DETAIL_PREFIX) + "hades-web", true);
  for (const char* key :
       {"tv.hdr",           "tv.dv",           "tv.dvversion",    "tv.vrrmin",        "tv.vrrmax",       "tv.frl",
        "tv.frllanes",      "tv.frlgbps",      "tv.tmdsmhz",      "tv.features",      "tv.path",         "tv.address",
        "tv.audio",         "tv.converter",    "tv.converterdv",  "out.display",      "out.connector",   "out.driver",
        "out.mode",         "out.signal",      "out.eotf",        "out.colorspace",   "out.primaries",   "out.depth",
        "out.depthkind",    "out.depthwhy",    "out.linkformat",  "out.link",         "out.frllanes",    "out.frlgbps",
        "out.tmdsmhz",      "out.pixelformat", "out.vrr",         "out.vrrtext",      "out.mastering",   "out.cll",
        "out.colour",       "out.said",        "out.differs",
        "out.hdr10plus",    "out.ratefit",     "out.fbformat",    "out.stereo",       "out.sdrashdr10",  "dv.state",
        "dv.reason",        "dv.mode",         "dv.transport",    "dv.source",        "dv.layers",       "dv.fel",
        "dv.vsif",          "dv.signal",       "src.hdrtype",     "src.dv",           "src.mastering",   "src.cll",
        "sum.state",        "sum.head",        "sum.code",        "sum.arg",          "sum.todo",        "sum.vbadge",
        "sum.abadge",       "video.size",      "video.color",     "video.decoding",   "video.tonemap",   "video.upscaler",
        "video.bands",      "video.edges",     "video.sharpness", "video.stretch",
        "audio.format",     "audio.path",      "audio.sent",      "audio.channels",   "audio.rate",      "audio.bits",
        "audio.why",        "audio.decl",      "audio.objects",   "fix.name",         "fix.value",       "fix.kind",
        "fix.setting"})
    if (const std::string value = home->GetProperty(std::string("hades.") + key).asString(); !value.empty())
      facts[key] = value;
  out["facts"] = std::move(facts);
  out["plays"] = Player()->IsPlayingVideo();
#ifdef HAVE_GBM
  if (const auto* gbm = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbm*>(CServiceBroker::GetWinSystem()))
    if (const auto display = gbm->DeclaredDisplay())
    {
      out["edid"] = StringUtils::ToHexadecimal(
          std::string_view(reinterpret_cast<const char*>(display->Edid().data()), display->Edid().size()));
      out["formats"] = FormatsTaken(*display);
    }
#endif
  return out;
}

// ---------------------------------------------------------------------------------- test pictures

struct Pattern
{
  const char* file;
  uint32_t name;
};
constexpr std::array PATTERNS{Pattern{"hades-patterns-sdr.mkv", 63803}, Pattern{"hades-patterns-hdr10.mkv", 63805},
                              Pattern{"hades-patterns-dv81.mkv", 63807}, Pattern{"hades-patterns-dv81-black.mkv", 63844}};
constexpr const char* PATTERNS_IN = "/usr/share/hades/patterns/";

int PatternNow()
{
  const std::string file = Player()->IsPlayingVideo() ? g_application.CurrentFile() : "";
  for (size_t i = 0; i < PATTERNS.size(); ++i)
    if (file == std::string(PATTERNS_IN) + PATTERNS[i].file)
      return static_cast<int>(i) + 1;
  return 0;
}

void ShowPattern(int which, const CAnswer& answer)
{
  if (!which)
  {
    const bool on = PatternNow() != 0;
    answer(on ? Result::DONE : Result::NOTHING);
    if (on)
      g_application.StopPlaying();
    return;
  }
  const Pattern& pattern = PATTERNS[static_cast<size_t>(which - 1)];
  const std::string path = std::string(PATTERNS_IN) + pattern.file;
  if (!XFILE::CFile::Exists(path))
    return answer(Result::NOTHING);
  answer(Result::DONE);
  auto item = std::make_unique<CFileItem>(path, false);
  item->SetLabel(CGUIUtils::GetHadesString(pattern.name, 55800 + (pattern.name - 63800)));
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_MEDIA_PLAY, 0, 0, static_cast<void*>(item.release()));
}

// ---------------------------------------------------------------------------------- what ends by itself

std::unique_ptr<CTimer> g_watch;

void LetGo()
{
  const int64_t now = Clock();
  if (g_held && now > g_held)
    Original(false);
  if (HADES_SCOPES::IsOpenAfar() && now - g_asked > METERS_LEFT_MS)
  {
    HADES_SCOPES::CloseAfar();
    const std::lock_guard lock(g_photoLock);
    g_photo.reset();
    g_making = 0;
  }
  if (!g_held && !HADES_SCOPES::IsOpenAfar() && g_watch)
    g_watch->Stop(true); // (Watch() starts it again, and one that still runs does not start)
}

//! Looks after what a phone that went away would leave on
void Watch()
{
  if (!g_watch)
    g_watch = std::make_unique<CTimer>([] { OnApplication(LetGo); });
  if (!g_watch->IsRunning())
    g_watch->Start(1000ms, true);
}

//! The analyser is wanted, from now and for a few seconds
bool Measure()
{
  if (!Player()->IsPlayingVideo())
    return false;
  g_asked = Clock();
  HADES_SCOPES::OpenAfar();
  Watch();
  return true;
}

// ---------------------------------------------------------------------------------- the analyser as it goes

//! Half as wide and as high: a fourth of its size, for a line where the other one takes long
HADES_SCOPES::SmallPicture Half(const HADES_SCOPES::SmallPicture& whole)
{
  HADES_SCOPES::SmallPicture out{whole.width / 2, whole.height / 2, {}};
  out.pixels.resize(static_cast<size_t>(out.width) * out.height);
  for (int y = 0; y < out.height; ++y)
  {
    const uint32_t* above = whole.pixels.data() + static_cast<size_t>(2 * y) * whole.width;
    const uint32_t* below = above + whole.width;
    uint32_t* to = out.pixels.data() + static_cast<size_t>(y) * out.width;
    for (int x = 0; x < out.width; ++x, above += 2, below += 2)
      for (int shift = 0; shift < 32; shift += 8)
      {
        const auto part = [shift](uint32_t p) { return p >> shift & 0xFF; };
        to[x] |= (part(above[0]) + part(above[1]) + part(below[0]) + part(below[1]) + 2) / 4 << shift;
      }
  }
  return out;
}

//! What the analyser of the player sees, for who follows it (Live.h): its thread, but for Off()
class CAnalyser : public ILiveSource
{
public:
  void Begin() override
  {
    m_afar = {};
    m_picture = {};
    m_images = {};
    m_is = Plays::NOT_KNOWN;
    m_on = true;
  }
  void Keep() override
  {
    // (whether a video plays, and the analyser itself, are of that thread; nobody waits for it)
    OnApplication(
        [this]
        {
          if (m_on)
            m_is = Measure() ? Plays::VIDEO : Plays::NOTHING;
        });
  }
  //! The application thread: what it asked of it and has not been done yet, is not
  void Off() { m_on = false; }
  void Want(int size) override { HADES_SCOPES::AskPicture(size == LiveAsk::HALF ? 0 : static_cast<size_t>(size)); }
  Plays Is() override { return m_is; }
  Now Take(bool picture) override
  {
    const uint64_t before = m_afar.generation;
    HADES_SCOPES::TakeAfar(m_afar, before);
    // (it was closed, and began again)
    if (m_afar.generation < before)
      m_picture = {};
    if (picture && HADES_SCOPES::TakePicture(m_picture, m_picture.generation))
    {
      m_images = {};
      // (there was another one between the two: the numbers are those of the picture)
      if (m_picture.generation != m_afar.generation)
        HADES_SCOPES::TakeAfar(m_afar, m_afar.generation);
    }
    return {m_afar.generation, m_picture.generation};
  }
  Told Tell(const LiveAsk& ask, bool newer, bool picture) override
  {
    Told told;
    CVariant out(CVariant::VariantTypeObject);
    if (ask.graphs & LiveAsk::LAST)
      LastOnes(out, !ask.has,
               [this, &told](CVariant&, const char*, View bytes)
               {
                 m_last.assign(bytes.begin(), bytes.end()); // (they are nobody's when it returns)
                 told.parts.push_back({"last", m_last});
               });
    if (newer)
    {
      Figures(out, m_afar, ask.graphs, [&told](CVariant&, const char* name, View bytes) { told.parts.push_back({name, bytes}); });
      if (picture && m_afar.shown.state == HADES_SCOPES::State::MEASURED)
        AddPicture(out, ask, told);
    }
    told.said = Json(out);
    return told;
  }

private:
  const Bytes& Image(bool before, bool half)
  {
    Bytes& image = m_images[before][half];
    if (const auto& small = before ? m_picture.before : m_picture.now; image.empty() && !small.pixels.empty())
      image = half ? Jpeg(Half(small)) : Jpeg(small);
    return image;
  }
  void AddPicture(CVariant& out, const LiveAsk& ask, Told& told)
  {
    const bool half = ask.size == LiveAsk::HALF;
    const Bytes& image = Image(false, half);
    if (image.empty())
      return;
    told.parts.push_back({"look", image});
    if (ask.before)
      if (const Bytes& was = Image(true, half); !was.empty())
        told.parts.push_back({"was", was});
    if (!ask.limits || m_picture.clipped.empty())
      return;
    // (where it is at its limit, and from which row to which, in parts of its height: ClipNumbers())
    CVariant rows(CVariant::VariantTypeArray);
    for (const float row : m_picture.rows)
      rows.push_back(std::round(static_cast<double>(row) * 65535.0) / 65535.0);
    out["rows"] = std::move(rows);
    told.parts.push_back({"cells", m_picture.clipped});
  }

  std::atomic<Plays> m_is{Plays::NOT_KNOWN};
  std::atomic<bool> m_on{false};
  HADES_SCOPES::Afar m_afar;
  HADES_SCOPES::AfarPicture m_picture;
  std::array<std::array<Bytes, 2>, 2> m_images; //!< made of it: [before][half]
  std::vector<uint8_t> m_last;
};
CAnalyser g_analyser;
CLive g_live(g_analyser);
} // namespace

void Live(const LiveAsk& ask, const CAnswer& answer)
{
  g_live.Ask(ask,
             [answer](Result result, Bytes&& given)
             {
               if (result == Result::DONE)
                 answer.Data(std::string(given.begin(), given.end()));
               else
                 answer(result);
             });
}

Result TryAgain(const std::string& id, const std::string& value)
{
  const auto number = Whole(value);
  return number ? TryOne(id, *number, false) : Result::NOT_THAT;
}

bool OnASide(const std::string& id, int value)
{
  return std::ranges::any_of(g_sides,
                             [&](const std::vector<Set>& side)
                             { return std::ranges::any_of(side, [&](const Set& set) { return set.setting == id && set.value == value; }); });
}

Result ProfilesAgain(const std::string& text)
{
  const auto profiles = Parse(text);
  ++g_changes;
  return profiles && LIST::Replace(*profiles) ? Result::DONE : Result::NOTHING;
}

void Picture(const Order& order, const CAnswer& answer)
{
  switch (order.op)
  {
    case Op::METERS:
      return Measure() ? answer(Meters(order.number)) : answer(Result::NOTHING);
    case Op::LOOK:
      return Measure() ? Look(order.number, answer) : answer(Result::NOTHING);
    case Op::PAST:
      return answer(Past(order.number));
    case Op::TRY:
    {
      const auto value = Whole(order.text);
      return answer(value && IsProfileSetting(order.name) ? TryOne(order.name, *value, true) : Result::NOT_THAT);
    }
    case Op::TRY_MANY:
      return answer(TryMany(order.text));
    case Op::TRY_SAVE:
      return Save(order, answer);
    case Op::TRY_DROP:
      answer(TRIAL::State().values.empty() && !g_held ? Result::NOTHING : Result::DONE);
      return EndTrial("dropped from a phone");
    case Op::TRY_SIDE:
      return answer(Side(order.number));
    case Op::PROFILE:
      return answer(Choose(order.number));
    case Op::ORIGINAL:
      return answer(Original(order.number != 0));
    case Op::PATTERN:
      return ShowPattern(order.number, answer);
    case Op::PROFILES:
      return answer(Profiles());
    case Op::PROFILES_OUT:
      return answer.Data(LIST::FileText());
    case Op::PROFILES_IN:
      return Import(order, answer);
    case Op::PROFILE_PUT:
      return answer(Put(order));
    case Op::RULE_MOVE:
      return answer(Move(order.number));
    case Op::RULE_OUT:
    {
      std::vector<Profile> profiles = LIST::All();
      if (order.number > static_cast<int>(profiles.size()))
        return answer(Result::NOTHING);
      profiles.erase(profiles.begin() + order.number - 1);
      return answer(Replace(profiles));
    }
    case Op::SIGNAL:
      return answer(Signal());
    default:
      return;
  }
}

Result ChooseProfile(const std::string& name)
{
  if (name.empty())
    return Choose(-1);
  const auto profiles = LIST::All();
  const auto found = std::ranges::find(profiles, name, &Profile::name);
  return found == profiles.end() ? Result::NOT_THAT : Choose(static_cast<int>(found - profiles.begin()));
}

void TellPicture(const Tell& tell)
{
  Remember();
  CVariant out(CVariant::VariantTypeObject);
  const bool plays = Player()->IsPlayingVideo();
  const auto trial = plays ? TRIAL::State() : TRIAL::Now{};
  if (!plays && (g_side || !g_sides[0].empty() || !g_sides[1].empty()))
    g_sides = {}, g_side = 0;
  // (the values that were tried end with their film, and what they were with them)
  static bool tried = false;
  if (tried && trial.values.empty() && g_sides[0].empty() && g_sides[1].empty())
    History().ForgetTried();
  tried = !trial.values.empty();
  out["v"] = g_changes;
  out["can"] = trial.can;
  out["held"] = trial.held;
  out["side"] = g_side;
  CVariant values(CVariant::VariantTypeObject);
  for (const Set& set : trial.values)
    values[set.setting] = set.value;
  out["try"] = std::move(values);
  if (const auto decision = plays ? DecisionOf(Video()) : nullptr)
  {
    out["on"] = decision->on;
    out["profile"] = decision->profile;
    out["name"] = decision->name;
    out["by"] = decision->forced ? (decision->byFolder ? "folder" : "hand") : "rule";
    out["route"] = WayOut();
  }
  out["pattern"] = PatternNow();
  tell("pic", Level::PICTURE, out);
}

void StopPicture()
{
  if (g_held)
    TRIAL::Hold(false);
  EndTrial("Hades in the browser is off");
  g_live.Stop(); // (before what it looks at)
  g_analyser.Off();
  HADES_SCOPES::CloseAfar();
  if (g_watch)
    g_watch->Stop(true);
  g_watch.reset();
  g_lost.clear();
  g_lostOf.clear();
  const std::lock_guard lock(g_photoLock);
  g_photo.reset();
  g_making = 0;
}

} // namespace HADESWEB::PARTS
