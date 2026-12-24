/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Parts.h"
#include "ServiceBroker.h"
#include "SettingsList.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "dialogs/GUIDialogYesNo.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/guiinfo/GUIInfoLabel.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "messaging/helpers/DialogHelper.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/DisplaySettings.h"
#include "settings/HadesProfilesKodi.h"
#include "settings/SettingAddon.h"
#include "settings/SettingControl.h"
#include "settings/SettingPath.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/dialogs/GUIDialogSettingsBase.h"
#include "settings/lib/ISettingCallback.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingSection.h"
#include "settings/windows/GUIControlSettings.h"
#include "threads/Timer.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "view/ViewStateSettings.h"
#ifdef HAVE_DVBRIDGE
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cmath>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

using namespace std::chrono_literals;

namespace HADESWEB::PARTS
{
namespace
{
constexpr int64_t TRIAL_MS = 15000; //!< as long as Kodi waits for its own question about a resolution
constexpr size_t MOST_OPTIONS = 1000;

struct Option
{
  std::string value;
  std::string label;
};

std::shared_ptr<CSettings> Kodi()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  return component ? component->GetSettings() : nullptr;
}

std::string Label(int id)
{
  return id > 0 ? CGUIDialogSettingsBase::SettingText(static_cast<uint32_t>(id)) : "";
}

About AboutOf(const std::shared_ptr<CSetting>& setting)
{
  About about;
  about.level = static_cast<int>(setting->GetLevel());
  about.label = setting->GetLabel();
  const auto kind = [](SettingType type) -> std::string_view
  {
    switch (type)
    {
      case SettingType::Boolean:
        return "boolean";
      case SettingType::Integer:
        return "integer";
      case SettingType::Number:
        return "number";
      case SettingType::String:
        return "string";
      default:
        return "";
    }
  };
  about.type = kind(setting->GetType());
  if (std::dynamic_pointer_cast<CSettingPath>(setting) || std::dynamic_pointer_cast<CSettingAddon>(setting))
    about.type = "path";
  else if (setting->GetType() == SettingType::List)
  {
    const SettingType of = std::static_pointer_cast<CSettingList>(setting)->GetElementType();
    about.type = of == SettingType::Integer ? "list[integer]" : of == SettingType::String ? "list[string]" : "";
  }
  if (const auto control = setting->GetControl())
  {
    static const std::array<std::string, 7> CONTROLS{"toggle", "spinner", "list",       "slider",
                                                     "edit",   "button",  "colorbutton"};
    const std::string type = control->GetType();
    if (const auto it = std::ranges::find(CONTROLS, type); it != CONTROLS.end())
      about.control = *it;
  }
  return about;
}

std::shared_ptr<CSettingCategory> CategoryOf(const std::string& name)
{
  const auto settings = Kodi();
  const size_t dot = name.find('.');
  const auto section = settings && IsCategory(name) ? settings->GetSection(name.substr(0, dot)) : nullptr;
  if (section)
    for (const auto& category : section->GetCategories())
      if (category->GetId() == name.substr(dot + 1))
        return category;
  return nullptr;
}

//! Every setting that is offered, with its category (they are read once, when Kodi starts)
const std::map<std::string, size_t>& Offered()
{
  static std::map<std::string, size_t> all;
  if (all.empty())
    for (size_t i = 0; i < CATEGORIES.size(); ++i)
      if (const auto category = CategoryOf(std::string(CATEGORIES[i])))
        for (const auto& group : category->GetGroups())
          for (const auto& setting : group->GetSettings())
            if (IsOffered(AboutOf(setting)))
              all.emplace(setting->GetId(), i);
  return all;
}

//! One that is offered and that the TV shows now too
std::shared_ptr<CSetting> Find(const std::string& id)
{
  const auto settings = Kodi();
  if (!settings || !Offered().contains(id))
    return nullptr;
  auto setting = settings->GetSetting(id);
  return setting && setting->IsVisible() && setting->MeetsRequirements() ? setting : nullptr;
}

// ---- what a setting may be

std::string Worded(const CSettingInt& setting, int value)
{
  const auto range = std::dynamic_pointer_cast<const CSettingControlFormattedRange>(setting.GetControl());
  if (!range)
    return std::to_string(value);
  if (value == setting.GetMinimum() && range->GetMinimumLabel() > -1)
    return Label(range->GetMinimumLabel());
  if (range->GetFormatLabel() > -1)
    return StringUtils::Format(Label(range->GetFormatLabel()), value);
  return range->GetFormatString().empty() ? std::to_string(value)
                                          : StringUtils::Format(range->GetFormatString(), value);
}

//! One to ask things that change it: a clone tells Kodi what becomes of it as if it were the setting, and this one
//! tells nobody
template<class T>
std::shared_ptr<T> CopyOf(const T& setting)
{
  const auto copy = setting.Clone(setting.GetId());
  copy->SetCallback(nullptr);
  return std::static_pointer_cast<T>(copy);
}

//! The values that a setting offers, as the settings window lists them; empty: a range (or any)
std::vector<Option> OptionsOf(const std::shared_ptr<const CSetting>& setting)
{
  std::vector<Option> out;
  const auto addon = [](int label, const std::string& id)
  {
    const std::string text = id.empty() ? "" : CServiceBroker::GetResourcesComponent().GetLocalizeStrings().GetAddonString(id, label);
    return text.empty() ? Label(label) : text;
  };
  if (setting->GetType() == SettingType::List)
    return OptionsOf(std::static_pointer_cast<const CSettingList>(setting)->GetDefinition());
  // (what fills a list may also change the setting to a value of that list)
  if (setting->GetType() == SettingType::Integer)
  {
    const auto integer = std::static_pointer_cast<const CSettingInt>(setting);
    SettingOptionsSort sort = integer->GetOptionsSort();
    switch (integer->GetOptionsType())
    {
      case SettingOptionsType::StaticTranslatable:
        for (const auto& o : integer->GetTranslatableOptions())
          out.push_back({std::to_string(o.value), addon(o.label, o.addonId)});
        break;
      case SettingOptionsType::Static:
        for (const auto& o : integer->GetOptions())
          out.push_back({std::to_string(o.value), o.label});
        break;
      case SettingOptionsType::Dynamic:
        for (const auto& o : CopyOf(*integer)->UpdateDynamicOptions())
          out.push_back({std::to_string(o.value), o.label});
        break;
      default:
        sort = SettingOptionsSort::NoSorting;
        if (std::dynamic_pointer_cast<const CSettingControlFormattedRange>(integer->GetControl()) && integer->GetStep() > 0)
          for (int i = integer->GetMinimum(); i <= integer->GetMaximum() && out.size() < MOST_OPTIONS; i += integer->GetStep())
            out.push_back({std::to_string(i), Worded(*integer, i)});
        break;
    }
    if (sort != SettingOptionsSort::NoSorting)
      std::ranges::stable_sort(out, [sort](const Option& a, const Option& b)
                               {
                                 const int order = StringUtils::CompareNoCase(a.label, b.label);
                                 return sort == SettingOptionsSort::Ascending ? order < 0 : order > 0;
                               });
  }
  else if (setting->GetType() == SettingType::String)
  {
    const auto text = std::static_pointer_cast<const CSettingString>(setting);
    switch (text->GetOptionsType())
    {
      case SettingOptionsType::StaticTranslatable:
        for (const auto& [label, value] : text->GetTranslatableOptions())
          out.push_back({value, Label(label)});
        break;
      case SettingOptionsType::Static:
        for (const auto& o : text->GetOptions())
          out.push_back({o.value, o.label});
        break;
      case SettingOptionsType::Dynamic:
        for (const auto& o : CopyOf(*text)->UpdateDynamicOptions())
          out.push_back({o.value, o.label});
        break;
      default:
        break;
    }
    if (text->GetOptionsSort() != SettingOptionsSort::NoSorting)
      std::ranges::stable_sort(out, [&text](const Option& a, const Option& b)
                               {
                                 const int order = StringUtils::CompareNoCase(a.label, b.label);
                                 return text->GetOptionsSort() == SettingOptionsSort::Ascending ? order < 0 : order > 0;
                               });
  }
  return out;
}

template<class T>
std::optional<T> Read(const std::string& text)
{
  T value{};
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc() || end != text.data() + text.size())
    return std::nullopt;
  return value;
}

//! Whether the settings window could give the setting this value
bool Takes(const std::shared_ptr<CSetting>& setting, const std::string& value)
{
  const auto listed = [&setting](const std::string& one)
  { return std::ranges::any_of(OptionsOf(setting), [&one](const Option& o) { return o.value == one; }); };
  switch (setting->GetType())
  {
    case SettingType::Boolean:
      return value == "true" || value == "false";
    case SettingType::Integer:
    {
      const auto integer = std::static_pointer_cast<CSettingInt>(setting);
      const auto number = Read<int>(value);
      if (!number)
        return false;
      if (AboutOf(setting).control != "slider")
        return listed(value);
      return *number >= integer->GetMinimum() && *number <= integer->GetMaximum() &&
             (integer->GetStep() <= 1 || (*number - integer->GetMinimum()) % integer->GetStep() == 0);
    }
    case SettingType::Number:
    {
      const auto number = std::static_pointer_cast<CSettingNumber>(setting);
      const auto v = Read<double>(value);
      if (!v || !std::isfinite(*v) || *v < number->GetMinimum() - 1e-9 || *v > number->GetMaximum() + 1e-9)
        return false;
      const double steps = number->GetStep() > 0 ? (*v - number->GetMinimum()) / number->GetStep() : 0;
      return std::abs(steps - std::round(steps)) < 1e-3;
    }
    case SettingType::String:
      if (AboutOf(setting).control == "colorbutton")
        return value.size() == 8 &&
               std::ranges::all_of(value, [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'); });
      return listed(value);
    case SettingType::List:
    {
      const auto list = std::static_pointer_cast<CSettingList>(setting);
      const std::vector<std::string> parts =
          value.empty() ? std::vector<std::string>() : StringUtils::Split(value, list->GetDelimiter());
      const std::set<std::string> once(parts.begin(), parts.end());
      return once.size() == parts.size() && static_cast<int>(parts.size()) >= std::max(0, list->GetMinimumItems()) &&
             (list->GetMaximumItems() <= 0 || static_cast<int>(parts.size()) <= list->GetMaximumItems()) &&
             std::ranges::all_of(parts, listed);
    }
    default:
      return false;
  }
}

// ---- what the page is told of a setting

//! What is written before and after the number of a slider, and its decimals: empty where it does not just say it
CVariant Pattern(const std::shared_ptr<CSetting>& setting, double low, double high, double step, bool whole)
{
  const auto say = [&](double v)
  {
    const auto of = [whole](double n) { return whole ? CVariant{static_cast<int>(n)} : CVariant{n}; };
    return CGUIControlSliderSetting::GetText(setting, of(v), of(low), of(step), of(high), nullptr);
  };
  const auto parts = [&](double v) -> std::optional<std::tuple<std::string, std::string, int>>
  {
    const std::string text = say(v);
    const size_t from = text.find_first_of("-0123456789");
    if (from == std::string::npos)
      return std::nullopt;
    size_t to = from + 1;
    while (to < text.size() && (std::isdigit(static_cast<unsigned char>(text[to])) || text[to] == '.'))
      ++to;
    const std::string number = text.substr(from, to - from);
    const auto read = Read<double>(number);
    if (!read || std::abs(*read - v) > step / 2 + 1e-9)
      return std::nullopt;
    const size_t dot = number.find('.');
    return std::tuple{text.substr(0, from), text.substr(to), dot == std::string::npos ? 0 : static_cast<int>(number.size() - dot - 1)};
  };
  const auto a = parts(low), b = parts(high), c = parts(low + step);
  CVariant out(CVariant::VariantTypeArray);
  if (!a || a != b || a != c)
    return out;
  out.push_back(std::get<0>(*a));
  out.push_back(std::get<1>(*a));
  out.push_back(std::get<2>(*a));
  return out;
}

CVariant Values(const std::shared_ptr<CSetting>& setting, const std::string& value)
{
  if (setting->GetType() != SettingType::List)
    return CVariant{value};
  CVariant out(CVariant::VariantTypeArray);
  if (!value.empty())
    for (const std::string& one : StringUtils::Split(value, std::static_pointer_cast<CSettingList>(setting)->GetDelimiter()))
      out.push_back(one);
  return out;
}

std::string DefaultOf(const std::shared_ptr<CSetting>& setting)
{
  const auto copy = CopyOf(*setting);
  copy->Reset();
  return copy->ToString();
}

CVariant Told(const std::shared_ptr<CSetting>& setting)
{
  CVariant out(CVariant::VariantTypeObject);
  const About about = AboutOf(setting);
  out["id"] = setting->GetId();
  out["n"] = Label(setting->GetLabel());
  if (const std::string help = Label(setting->GetHelp()); !help.empty())
    out["h"] = help;
  out["l"] = about.level;
  out["v"] = Values(setting, setting->ToString());
  out["d"] = Values(setting, DefaultOf(setting));
  if (!setting->IsEnabled())
    out["off"] = true;
  if (MayGoBlack(setting->GetId()))
    out["black"] = true;
  if (TriedAtTheTv(setting->GetId()))
    out["tv"] = true;
  const auto range = [&](double low, double high, double step, bool whole)
  {
    out["k"] = "slide";
    out["min"] = low;
    out["max"] = high;
    out["step"] = step;
    out["say"] = Pattern(setting, low, high, step, whole);
  };
  if (about.type == "boolean")
    out["k"] = "bool";
  else if (about.control == "colorbutton")
    out["k"] = "color";
  else if (about.control == "slider" && about.type == "integer")
  {
    const auto s = std::static_pointer_cast<CSettingInt>(setting);
    range(s->GetMinimum(), s->GetMaximum(), std::max(1, s->GetStep()), true);
  }
  else if (about.type == "number")
  {
    const auto s = std::static_pointer_cast<CSettingNumber>(setting);
    range(s->GetMinimum(), s->GetMaximum(), s->GetStep(), false);
  }
  else
  {
    out["k"] = setting->GetType() == SettingType::List ? "many" : "pick";
    if (setting->GetType() == SettingType::List)
      out["sep"] = std::static_pointer_cast<CSettingList>(setting)->GetDelimiter();
    CVariant options(CVariant::VariantTypeArray);
    for (const Option& o : OptionsOf(setting))
    {
      CVariant one(CVariant::VariantTypeArray);
      one.push_back(o.value);
      one.push_back(o.label);
      options.push_back(std::move(one));
    }
    out["o"] = std::move(options);
  }
#ifdef HAVE_DVBRIDGE
  // (the profile of the film that plays gives it another value: the setting's own is not the one that counts now)
  using namespace KODI::SETTINGS::PROFILES;
  if (const auto given = Override(setting->GetId().c_str(), DVBRIDGE::VideoNumber()))
    if (const auto decision = DecisionOf(DVBRIDGE::VideoNumber()))
    {
      out["by"] = decision->trial ? "" : decision->name;
      out["now"] = setting->GetType() == SettingType::Boolean ? std::string(*given ? "true" : "false") : std::to_string(*given);
    }
#endif
  return out;
}

// ---- changing them

struct Trial
{
  std::string id;
  std::string name;
  int64_t until{0};
};
std::optional<Trial> g_trial;

//! What changes the settings of the list, from here or from the TV
class CWatch : public ISettingCallback
{
public:
  std::atomic<int> changes{0};
  bool on{false};
  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override { ++changes; }
};
CWatch g_watch;

std::unique_ptr<CTimer> g_save;
//! Written to the disk when the finger stops, away from the thread that draws
void SaveSoon()
{
  if (!g_save)
    g_save = std::make_unique<CTimer>(
        []
        {
          if (const auto settings = Kodi())
            settings->Save();
        });
  // (a timer that was told to stop is still running for a moment, and then Start() does nothing)
  if (!g_save->Restart())
    g_save->Start(1500ms);
}

using Puts = std::vector<std::pair<std::shared_ptr<CSetting>, std::string>>;

//! Those that ask by themselves, as they change (CDisplaySettings::OnSettingChanging())
bool KodiAsks(const std::string& id)
{
  return id == CSettings::SETTING_VIDEOSCREEN_MONITOR || id == CSettings::SETTING_VIDEOSCREEN_SCREEN ||
         id == CSettings::SETTING_VIDEOSCREEN_RESOLUTION || id == CSettings::SETTING_VIDEOSCREEN_SCREENMODE;
}

/*!
 * Gives the settings those values. One that may leave the screen black is asked about at the TV, and on the phone
 * (KeepSetting()): with no yes in fifteen seconds, whoever is there, it goes back. It does not return until then.
 */
void Do(const Puts& puts, bool remember)
{
  std::vector<std::pair<std::shared_ptr<CSetting>, std::string>> before;
  bool asks = false;
  const int batch = puts.size() > 1 ? History().Batch() : 0;
  for (const auto& [setting, value] : puts)
  {
    const bool black = MayGoBlack(setting->GetId());
    const std::string was = setting->ToString();
    if (was == value)
      continue;
    if (black)
      g_trial = {setting->GetId(), Label(setting->GetLabel()), Clock() + TRIAL_MS};
    setting->FromString(value);
    if (black && !KodiAsks(setting->GetId()))
    {
      asks = true;
      before.emplace_back(setting, was);
    }
    else if (const std::string now = setting->ToString(); remember && now != was)
      History().Did({batch, false, setting->GetId(), was, now}, Clock());
  }
  if (asks)
  {
    g_trial = {before.size() == 1 ? before[0].first->GetId() : "", before.size() == 1 ? Label(before[0].first->GetLabel()) : "",
               Clock() + TRIAL_MS};
    using namespace KODI::MESSAGING;
    const bool keeps = HELPERS::ShowYesNoDialogText(CVariant{Text(66342)}, CVariant{Text(66343)}, CVariant{Text(66345)},
                                                    CVariant{Text(66344)}, TRIAL_MS) == HELPERS::DialogResponse::CHOICE_YES;
    CLog::Log(LOGINFO, "Hades in the browser: {} changed from a phone: {}", before.size() == 1 ? before[0].first->GetId() : "settings",
              keeps ? "it stays" : "nobody said that the picture looks well, so it goes back");
    for (const auto& [setting, was] : before)
      if (!keeps)
        setting->FromString(was);
      else if (const std::string now = setting->ToString(); remember && now != was)
        History().Did({batch, false, setting->GetId(), was, now}, Clock());
  }
  g_trial.reset();
  ++g_watch.changes;
  SaveSoon();
}

/*!
 * Everything that may leave the screen black as it comes, at once and with no question: nobody sees one. What plays
 * stops, because its picture is the one that is not seen. The output that Kodi uses stays: it is another screen, not
 * another picture.
 */
void Safe(const CAnswer& answer)
{
  if (g_trial)
    return answer(PARTS::KeepSetting(false)); // (what is on trial now goes back first: that may be all)
  Puts puts;
  for (const auto& [id, category] : Offered())
    if ((MayGoBlack(id) && id != CSettings::SETTING_VIDEOSCREEN_MONITOR && id != CSettings::SETTING_VIDEOSCREEN_SCREEN) ||
        TriedAtTheTv(id))
      if (const auto setting = Find(id); setting && !setting->IsDefault())
        puts.emplace_back(setting, DefaultOf(setting));
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const bool plays = player->IsPlayingVideo();
  answer(puts.empty() && !plays ? Result::NOTHING : Result::DONE);
  if (plays)
    g_application.StopPlaying();
  const CDisplaySettings::CConfirmedChange confirmed;
  const int batch = History().Batch();
  for (const auto& [setting, value] : puts)
  {
    const std::string was = setting->ToString();
    setting->FromString(value);
    if (const std::string now = setting->ToString(); now != was)
      History().Did({batch, false, setting->GetId(), was, now}, Clock());
  }
  CLog::Log(LOGINFO, "Hades in the browser: a phone asked for a picture that surely is seen: {} settings are as they come",
            puts.size());
  ++g_watch.changes;
  SaveSoon();
}

//! A category, a few settings at a time (InPieces()): the lists of some take long to make
void Give(const std::string& name, const CAnswer& answer)
{
  struct Making
  {
    CVariant out{CVariant::VariantTypeObject};
    CVariant groups{CVariant::VariantTypeArray};
    std::deque<std::pair<std::shared_ptr<CSettingGroup>, std::deque<std::string>>> left;
    CVariant settings{CVariant::VariantTypeArray};
  };
  const auto category = CategoryOf(name);
  const auto making = std::make_shared<Making>();
  making->out["id"] = name;
  making->out["n"] = Label(category->GetLabel());
  making->out["level"] = static_cast<int>(CViewStateSettings::GetInstance().GetSettingLevel());
  for (const auto& group : category->GetGroups())
  {
    making->left.emplace_back(group, std::deque<std::string>());
    for (const auto& one : group->GetSettings())
      making->left.back().second.push_back(one->GetId());
  }
  InPieces(
      [making, answer]
      {
        for (const int64_t from = Clock(); Clock() - from < PIECE_MS;)
        {
          if (making->left.empty())
          {
            making->out["groups"] = std::move(making->groups);
            answer(making->out);
            return false;
          }
          auto& [group, ids] = making->left.front();
          if (!ids.empty())
          {
            if (const auto setting = Find(ids.front()))
              making->settings.push_back(Told(setting));
            ids.pop_front();
            continue;
          }
          if (!making->settings.empty())
          {
            CVariant g(CVariant::VariantTypeObject);
            g["n"] = Label(group->GetLabel());
            g["s"] = std::move(making->settings);
            making->groups.push_back(std::move(g));
          }
          making->settings = CVariant(CVariant::VariantTypeArray);
          making->left.pop_front();
        }
        return true;
      });
}

//! All of them in a few words, to look for one
CVariant All()
{
  CVariant out(CVariant::VariantTypeObject), names(CVariant::VariantTypeArray), all(CVariant::VariantTypeArray);
  for (const auto& name : CATEGORIES)
  {
    const auto category = CategoryOf(std::string(name));
    CVariant one(CVariant::VariantTypeArray);
    one.push_back(std::string(name));
    one.push_back(category ? Label(category->GetLabel()) : "");
    names.push_back(std::move(one));
  }
  for (const auto& [id, category] : Offered())
    if (const auto setting = Find(id))
    {
      CVariant one(CVariant::VariantTypeArray);
      one.push_back(id);
      one.push_back(static_cast<int>(category));
      one.push_back(Label(setting->GetLabel()));
      one.push_back(Label(setting->GetHelp()));
      one.push_back(static_cast<int>(setting->GetLevel()));
      one.push_back(!setting->IsDefault());
      all.push_back(std::move(one));
    }
  out["level"] = static_cast<int>(CViewStateSettings::GetInstance().GetSettingLevel());
  out["cats"] = std::move(names);
  out["all"] = std::move(all);
  return out;
}
} // namespace

Result CheckSettings(const std::vector<std::pair<std::string, std::string>>& values)
{
  for (const auto& [id, value] : values)
  {
    const auto setting = Find(id);
    if (!setting || !Takes(setting, value))
      return Result::NOT_THAT;
    if (!setting->IsEnabled())
      return Result::NOTHING;
  }
  return g_trial ? Result::QUESTION : Result::DONE;
}

void PutSettings(const std::vector<std::pair<std::string, std::string>>& values, bool remember)
{
  Puts puts;
  for (const auto& [id, value] : values)
    if (const auto setting = Find(id))
      puts.emplace_back(setting, value);
  Do(puts, remember);
}

std::optional<std::string> SettingValue(const std::string& id)
{
  const auto setting = Find(id);
  return setting ? std::optional(setting->ToString()) : std::nullopt;
}

std::string SettingName(const std::string& id)
{
  const auto setting = Offered().contains(id) && Kodi() ? Kodi()->GetSetting(id) : nullptr;
  return setting ? Label(setting->GetLabel()) : id;
}

CVariant SettingTold(const std::string& id)
{
  const auto setting = Offered().contains(id) && Kodi() ? Kodi()->GetSetting(id) : nullptr;
  return setting ? Told(setting) : CVariant{};
}

CVariant ControlTold(const std::string& id)
{
  const auto setting =
      KODI::SETTINGS::PROFILES::IsProfileSetting(id) && Kodi() ? Kodi()->GetSetting(id) : nullptr;
  if (!setting)
    return {};
  CVariant out = Told(setting);
  // (one that is not in the settings of the TV either is only of the profiles: by itself it does nothing)
  if (!Offered().contains(id))
    out["only"] = true;
  return out;
}

Result KeepSetting(bool keep)
{
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto* dialog = manager.IsWindowActive(WINDOW_DIALOG_YES_NO) ? manager.GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO) : nullptr;
  if (!g_trial || !dialog)
    return Result::NOTHING;
  // (of that question only: another one is answered at the TV)
  const std::string head =
      KODI::GUILIB::GUIINFO::CGUIInfoLabel::GetLabel("$INFO[Control.GetLabel(1)]", WINDOW_DIALOG_YES_NO);
  if (head != Text(66342) && head != Text(13110))
    return Result::QUESTION;
  CGUIMessage message(GUI_MSG_CLICKED, keep ? CONTROL_YES_BUTTON : CONTROL_NO_BUTTON, dialog->GetID());
  dialog->OnMessage(message);
  return Result::DONE;
}

void Settings(const Order& order, const CAnswer& answer)
{
  switch (order.op)
  {
    case Op::SETTINGS:
      return CategoryOf(order.name) ? Give(order.name, answer) : answer(Result::NOT_THAT);
    case Op::SETTINGS_FIND:
      return answer(All());
    case Op::PICTURE_SAFE:
      return Safe(answer);
    case Op::SETTING_KEEP:
      return answer(KeepSetting(order.number != 0));
    case Op::SETTING_TO:
    case Op::SETTING_NORMAL:
    {
      const auto setting = Find(order.name);
      if (!setting)
        return answer(Result::NOT_THAT);
      const std::string value = order.op == Op::SETTING_TO ? order.text : DefaultOf(setting);
      const Result can = CheckSettings({{order.name, value}});
      answer(can);
      if (can == Result::DONE)
        Do({{setting, value}}, true);
      return;
    }
    case Op::SETTINGS_NORMAL:
    {
      if (!CategoryOf(order.name))
        return answer(Result::NOT_THAT);
      if (g_trial)
        return answer(Result::QUESTION);
      Puts puts;
      for (const auto& [id, category] : Offered())
        if (CATEGORIES[category] == order.name)
          if (const auto setting = Find(id); setting && setting->IsEnabled() && !setting->IsDefault())
            puts.emplace_back(setting, DefaultOf(setting));
      answer(puts.empty() ? Result::NOTHING : Result::DONE);
      return Do(puts, true);
    }
    default:
      return;
  }
}

void TellSettings(const Tell& tell)
{
  if (!g_watch.on && Kodi())
  {
    SettingsContainer ids;
    for (const auto& [id, category] : Offered())
      ids.insert(id);
    Kodi()->RegisterCallback(&g_watch, ids);
    g_watch.on = true;
  }
  CVariant out(CVariant::VariantTypeObject);
  out["n"] = g_watch.changes.load();
  out["back"] = static_cast<int>(History().Backs());
  out["again"] = static_cast<int>(History().Agains());
  if (g_trial)
  {
    CVariant trial(CVariant::VariantTypeObject);
    trial["id"] = g_trial->id;
    trial["n"] = g_trial->name;
    trial["until"] = g_trial->until;
    out["trial"] = std::move(trial);
  }
  tell("set", Level::PICTURE, out);
}

void StopSettings()
{
  if (g_watch.on && Kodi())
    Kodi()->UnregisterCallback(&g_watch);
  g_watch.on = false;
  if (g_save && g_save->IsRunning())
  {
    g_save->Stop(true);
    if (Kodi())
      Kodi()->Save();
  }
  g_save.reset();
}

} // namespace HADESWEB::PARTS
