/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HadesProfilesKodi.h"

#include "ServiceBroker.h"
#include "XBDateTime.h"
#ifdef HAVE_DVBRIDGE
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#endif
#include "cores/VideoPlayer/FilmChoiceFile.h"
#include "dialogs/GUIDialogFileBrowser.h"
#include "dialogs/GUIDialogNumeric.h"
#include "dialogs/GUIDialogSelect.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIKeyboardFactory.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "messaging/helpers/DialogHelper.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/HadesProfileCompare.h"
#include "settings/HadesProfileTrial.h"
#include "settings/HadesProfilesFile.h"
#include "settings/PictureDefaultsSetting.h"
#include "settings/SettingControl.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/dialogs/GUIDialogSettingsBase.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingDefinitions.h"
#include "settings/windows/GUIControlSettings.h"
#include "storage/MediaManager.h"
#include "utils/Digest.h"
#include "utils/DisplayIdentity.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <unistd.h>

using namespace KODI::MESSAGING;

namespace KODI::SETTINGS::PROFILES
{
namespace
{
// The decisions of the last two videos: the window system may still draw a picture of the one before
// when the first of the next is decided
std::mutex g_lock;
struct Kept
{
  unsigned int video = 0;
  std::shared_ptr<const Decision> decision;
  Facts facts; //!< what the video is, to decide it again when a profile is chosen for it by hand
};
Kept g_kept[2];

// Serialize the two parts of a choice. No file operation holds the picture lock.
std::mutex g_memoryLock;
KODI::FILMMEMORY::CFilmChoiceFile<CChosenMemory> g_chosenMemory{"hades-picture-profile.txt"};
KODI::FILMMEMORY::CFilmChoiceFile<CChosenMemory> g_folderMemory{"hades-picture-folder.txt"};
// (under g_lock) the keys of the playing file and its folder. Only the digests survive opening.
std::string g_fileKey;
std::string g_folderKey;
std::shared_ptr<const std::string> g_fileDirectory;
std::optional<Chosen> g_chosen;
std::optional<Chosen> g_chosenFolder;
uint64_t g_chosenGeneration = 0; //!< counts what is chosen by hand (DecideFor() takes the last)
bool g_fileDecided = false; //!< a video of the file that plays was decided (g_kept[0] is of it)

// (under g_lock) two profiles compared (settings/HadesProfileCompare.h): the decision of the one that is on is in
// g_kept[0] in place of the video's own. Whatever changes that place, the file, its choice or the rules ends the
// comparison first (Withdraw).
COMPARE::CComparison g_compare;
std::atomic<bool> g_comparing{false}; //!< for whoever looks at every key and every frame

// (under g_lock) values only tried in the video (settings/HadesProfileTrial.h): what it has with them is in g_kept[0]
// in place of its own decision, which the trial keeps
TRIAL::CTrial g_trial;

//! A change of the video's own decision while it plays, for the window system to read it again: told once g_lock is
//! released, so declared before it is taken
struct Withdraw
{
  bool changed = false;

  //! (under g_lock) the comparison, if there is one, ends with the video as it was
  bool End()
  {
    if (!g_compare.Active())
      return false;
    if (auto before = g_compare.End(g_kept[0].decision))
    {
      g_kept[0].decision = std::move(before);
      changed = true;
    }
    g_comparing = false;
    return true;
  }

  //! (under g_lock) the trial, if there is one, ends with the video as it was
  bool EndTrial()
  {
    if (!g_trial.Shows())
      return false;
    if (auto own = g_trial.End())
    {
      g_kept[0].decision = std::move(own);
      changed = true;
    }
    return true;
  }

  ~Withdraw()
  {
#ifdef HAVE_DVBRIDGE
    if (changed)
      DVBRIDGE::PictureProfileChanged();
#endif
  }
};

std::string ChosenText(const std::optional<Chosen>& chosen)
{
  return !chosen ? std::string("by the conditions of the profiles")
         : chosen->none ? std::string("no profile")
                        : "the profile \"" + chosen->name + "\"";
}

// Only namesakes need an identity beyond the name. Serialize this rule alone so changes to
// the order, file format or contents of the other rules do not change what the viewer chose.
std::string VariantOf(const Profile& profile)
{
  return KODI::UTILITY::CDigest::Calculate(KODI::UTILITY::CDigest::Type::SHA256, Serialize({profile}));
}

std::shared_ptr<CSettings> SettingsNow()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  return component ? component->GetSettings() : nullptr;
}

//! A setting that a profile sets, as it is now: a boolean as 1 or 0; nothing for another type or none
std::optional<int> CurrentOf(const CSettings& settings, const std::string& id)
{
  const std::shared_ptr<CSetting> s = settings.GetSetting(id);
  if (!s)
    return std::nullopt;
  if (s->GetType() == SettingType::Boolean)
    return std::static_pointer_cast<CSettingBool>(s)->GetValue() ? 1 : 0;
  if (s->GetType() == SettingType::Integer)
    return std::static_pointer_cast<CSettingInt>(s)->GetValue();
  return std::nullopt;
}

//! (3.0) The values of a setting whose options are made as they are asked for (the curves that the user drew, times); empty:
//! not one of those. Of a copy: asking for them can change the one that is asked
std::vector<std::pair<std::string, int>> DynamicOptions(const CSettingInt& setting)
{
  std::vector<std::pair<std::string, int>> out;
  if (setting.GetOptionsType() != SettingOptionsType::Dynamic)
    return out;
  const auto copy = std::static_pointer_cast<CSettingInt>(setting.Clone(setting.GetId()));
  copy->SetCallback(nullptr);
  for (const auto& option : copy->UpdateDynamicOptions())
    out.emplace_back(option.label, option.value);
  return out;
}

//! Whether a value is one that the setting offers: its options, or its minimum and maximum on its step
//! (as the settings window steps through them); a boolean takes 0 and 1
bool ValidFor(const CSettings& settings, const std::string& id, int value)
{
  const std::shared_ptr<CSetting> s = settings.GetSetting(id);
  if (!s)
    return false;
  if (s->GetType() == SettingType::Boolean)
    return value == 0 || value == 1;
  if (s->GetType() != SettingType::Integer)
    return false;
  const auto si = std::static_pointer_cast<CSettingInt>(s);
  if (!si->CheckValidity(value))
    return false;
  // (3.0: one whose values are made as they are asked for: within what it can be, also where it is not offered now, such
  // as a curve that was deleted, which the picture goes without)
  if (si->GetOptionsType() == SettingOptionsType::Dynamic)
    return id == CSettings::SETTING_VIDEOSCREEN_HADESCURVE      ? value >= 0 && value <= 999
           : id == CSettings::SETTING_VIDEOSCREEN_HADESFILMPEAK ? value == 0 || (value >= 100 && value <= 10000)
                                                                : value >= 0 && value <= 100;
  return !si->GetTranslatableOptions().empty() || si->GetStep() <= 1 ||
         (value - si->GetMinimum()) % si->GetStep() == 0;
}

//! The profiles saved; none where the text is not read (and why)
std::vector<Profile> Saved(const CSettings& settings, std::string* why)
{
  const std::string text = settings.GetSetting(SETTING_TEXT) ? settings.GetString(SETTING_TEXT) : "";
  std::optional<std::vector<Profile>> profiles = Parse(text, why);
  return profiles ? std::move(*profiles) : std::vector<Profile>();
}
} // namespace

static void DecideProfile(unsigned int video,
                          const Facts& facts,
                          std::optional<uint64_t> expectedChoice)
{
  Withdraw compared;
  const auto directory = CSpecialProtocol::ProfileDirectory();
  const auto settings = SettingsNow();
  if (!settings)
    return;
  const bool on = settings->GetSetting(SETTING_ON) && settings->GetBool(SETTING_ON);
  std::string why;
  const std::vector<Profile> profiles = Saved(*settings, &why);
  if (!why.empty())
    CLog::Log(LOGWARNING, "Picture profiles: the profiles saved are not read ({}): none is used", why);
  std::shared_ptr<const Decision> decision, tried;
  for (;;)
  {
    // the profile chosen by hand for the file that plays, if any (FileOpened(), ChooseForFile())
    std::optional<Chosen> chosen, folder;
    uint64_t generation = 0;
    {
      std::unique_lock lock(g_lock);
      if (g_fileDirectory && g_fileDirectory != directory)
        return;
      // A delayed menu update must not reuse the previous film's facts for the next film.
      if (expectedChoice && *expectedChoice != g_chosenGeneration)
        return;
      chosen = g_chosen;
      folder = g_chosenFolder;
      generation = g_chosenGeneration;
    }
    std::string gone;
    const int forced = on ? ForcedOf(chosen, profiles, &gone, VariantOf) : -1;
    if (!gone.empty())
      CLog::Log(LOGINFO, "Picture profiles: {}", gone);
    // Only -1 inherits. The explicit "None" at either level keeps each setting as it is.
    gone.clear();
    const int inherited = on && forced == -1 ? ForcedOf(folder, profiles, &gone, VariantOf) : -1;
    if (!gone.empty())
      CLog::Log(LOGINFO, "Picture profiles: folder: {}", gone);
    Decision result = Decide(
        facts, profiles, on,
        [&settings](const std::string& id, int value) { return ValidFor(*settings, id, value); },
        [&settings](const std::string& id) { return CurrentOf(*settings, id); },
        inherited != -1 ? inherited : forced);
    result.byFolder = inherited != -1;
    decision = std::make_shared<const Decision>(std::move(result));
    std::unique_lock lock(g_lock);
    // (chosen by hand again meanwhile: decided again with it)
    if (generation != g_chosenGeneration)
      continue;
    // A delayed first picture must not publish a decision made with another user's settings.
    if (directory != CSpecialProtocol::ProfileDirectory())
      return;
    compared.End();
    // (what is being tried in this file stays, over what was decided now)
    const bool newest = !(g_kept[1].decision && g_kept[1].video == video);
    if (newest && g_trial.Shows())
    {
      const auto shown = g_trial.Rebase(decision, [&settings](const std::string& id) { return CurrentOf(*settings, id); });
      tried = shown ? shown : decision;
      compared.changed = true;
    }
    // (a video decided again, for a profile chosen for it by hand: in its place)
    if (g_kept[1].decision && g_kept[1].video == video)
      g_kept[1] = {video, decision, facts};
    else
    {
      if (!g_kept[0].decision || g_kept[0].video != video)
        g_kept[1] = std::move(g_kept[0]);
      g_kept[0] = {video, tried ? tried : decision, facts};
    }
    g_fileDecided = true;
    break;
  }
  // (said where they are used or where there are some: a build without profiles says nothing)
  if (on || !profiles.empty())
    CLog::Log(LOGINFO, "{}", LogLine(facts, *decision));
}

void DecideFor(unsigned int video, const Facts& facts)
{
  DecideProfile(video, facts, std::nullopt);
}

//! What is known of the views of the video that plays changed: twoViews, stereo; none: as it was
static void ViewsChanged(std::optional<bool> twoViews, std::optional<bool> stereo)
{
  unsigned int video = 0;
  Facts facts;
  uint64_t generation = 0;
  {
    std::unique_lock lock(g_lock);
    if (!g_fileDecided || !g_kept[0].decision)
      return;
    Facts& known = g_kept[0].facts;
    if (!known.SetViews(twoViews.value_or(known.twoViews), stereo.value_or(known.stereo)))
      return;
    video = g_kept[0].video;
    facts = known;
    generation = g_chosenGeneration;
  }
  const auto settings = SettingsNow();
  if (!settings)
    return;
  const bool on = settings->GetSetting(SETTING_ON) && settings->GetBool(SETTING_ON);
  const bool decided = on && ViewsMatter(Saved(*settings, nullptr));
  if (decided)
  {
    CLog::Log(LOGINFO, "Picture profiles: the video is {} shown in 3D: it is decided again",
              facts.video.views == Views::IN_3D ? "now" : "no longer");
    DecideProfile(video, facts, generation);
  }
#ifdef HAVE_DVBRIDGE
  // (nothing is read again where nothing depends on it)
  if (decided || Override(CSettings::SETTING_VIDEOPLAYER_HADES3DBRIGHTER, video)
                         .value_or(CurrentOf(*settings, CSettings::SETTING_VIDEOPLAYER_HADES3DBRIGHTER).value_or(0)) > 0)
    DVBRIDGE::PictureProfileChanged();
#endif
}

void SetTwoViews(bool twoViews)
{
  ViewsChanged(twoViews, std::nullopt);
}

void SetShownIn3D(bool shown)
{
  ViewsChanged(std::nullopt, shown);
}

bool ShownIn3D(unsigned int video)
{
  std::unique_lock lock(g_lock);
  for (const Kept& k : g_kept)
    if (k.decision && k.video == video)
      return k.facts.video.views == Views::IN_3D;
  return false;
}

void FileOpened(const std::string& path,
                const std::shared_ptr<const std::string>& directory,
                const std::string& folder)
{
  const std::string key = path.empty() ? std::string{}
                                       : KODI::UTILITY::CDigest::Calculate(
                                             KODI::UTILITY::CDigest::Type::SHA256, path);
  std::string folderKey;
  if (!key.empty() && !folder.empty())
  {
    const auto settings = SettingsNow();
    if (settings && settings->GetSetting(SETTING_ON) && settings->GetBool(SETTING_ON))
      folderKey = KODI::UTILITY::CDigest::Calculate(KODI::UTILITY::CDigest::Type::SHA256, folder);
  }

  std::optional<Chosen> chosen, folderChoice;
  Withdraw compared;
  {
    std::unique_lock memoryLock(g_memoryLock);
    g_chosenMemory.Open(directory);
    if (!key.empty() && g_chosenMemory.Current())
      chosen = g_chosenMemory.Find(key);
    // Do not inherit a folder choice when a read error could have hidden a film override.
    if (!folderKey.empty())
    {
      g_folderMemory.Open(directory);
      if (g_chosenMemory.Ready() && g_folderMemory.Ready())
        folderChoice = g_folderMemory.Find(folderKey);
      else
        folderKey.clear();
    }

    std::unique_lock lock(g_lock);
    compared.End();
    compared.EndTrial();
    g_fileKey = key;
    g_folderKey = std::move(folderKey);
    g_chosenFolder = std::move(folderChoice);
    g_fileDirectory = directory;
    g_chosen = chosen;
    ++g_chosenGeneration;
    g_fileDecided = false;
  }
  if (chosen)
    CLog::Log(LOGINFO, "Picture profiles: chosen for this file by hand before: {}",
              ChosenText(chosen));
}

struct Selections
{
  std::optional<Chosen> video;
  std::optional<Chosen> folder;
  bool hasFolder{false};
};

static Selections ChosenForFile(uint64_t& generation)
{
  std::unique_lock lock(g_lock);
  generation = g_chosenGeneration;
  if (g_fileDirectory != CSpecialProtocol::ProfileDirectory())
    return {};
  return {g_chosen, g_chosenFolder, !g_folderKey.empty()};
}

bool ChooseForFile(const std::optional<Chosen>& chosen, uint64_t& generation, Scope scope)
{
  const bool forFolder = scope == Scope::FOLDER;
  if (forFolder)
  {
    const auto settings = SettingsNow();
    if (!settings || !settings->GetSetting(SETTING_ON) || !settings->GetBool(SETTING_ON))
      return false;
  }
  unsigned int video = 0;
  Facts facts;
  bool again = false;
  Withdraw compared;
  {
    std::unique_lock memoryLock(g_memoryLock);
    if (!g_chosenMemory.Current())
      return false;
    std::string key;
    {
      std::unique_lock lock(g_lock);
      if (g_fileKey.empty() || generation != g_chosenGeneration)
        return false;
      if (forFolder && (g_folderKey.empty() || !g_folderMemory.Ready()))
        return false;
      compared.End();
      key = forFolder ? g_folderKey : g_fileKey;
      (forFolder ? g_chosenFolder : g_chosen) = chosen;
      generation = ++g_chosenGeneration;
      // The first picture already uses the choice if the video has not started yet.
      if (g_fileDecided && g_kept[0].decision)
      {
        video = g_kept[0].video;
        facts = g_kept[0].facts;
        again = true;
      }
    }
    if (forFolder)
      g_folderMemory.Keep(key, chosen);
    else
      g_chosenMemory.Keep(key, chosen);
  }
  CLog::Log(LOGINFO,
            "Picture profiles: the user chose for this {}: {}; when applicable, each picture takes it "
            "from the next one: native Dolby Vision output, and a mapping that Hades set up with the "
            "video (Dolby Vision as HDR10 or SDR, Low-Latency, HDR10 adapted to the display), read it "
            "again",
            forFolder ? "folder" : "file",
            chosen      ? ChosenText(chosen)
            : forFolder ? "by the conditions of the profiles"
                        : "folder or automatic");
  // the video that plays, decided again with it
  if (again)
    DecideProfile(video, facts, generation);
  std::unique_lock lock(g_lock);
  return generation == g_chosenGeneration && g_fileDirectory == CSpecialProtocol::ProfileDirectory();
}

std::vector<Chosen> ChoicesInUse(int& current, uint64_t& generation, std::optional<int>& folderRow)
{
  folderRow.reset();
  const auto chosen = ChosenForFile(generation);
  const auto settings = SettingsNow();
  if (!settings || !settings->GetSetting(SETTING_ON) || !settings->GetBool(SETTING_ON))
    return {};
  if (chosen.hasFolder)
    folderRow = -1;
  return ManualChoices(Saved(*settings, nullptr), chosen.video, VariantOf, current, chosen.folder,
                       folderRow ? &*folderRow : nullptr);
}

namespace COMPARE
{
bool Active()
{
  return g_comparing.load(std::memory_order_relaxed);
}

bool Second()
{
  std::unique_lock lock(g_lock);
  return g_compare.Second();
}

bool WasBefore(bool second)
{
  std::unique_lock lock(g_lock);
  return g_compare.WasBefore(second);
}

//! (under g_lock) the video of now was decided, for this account
static bool Decided()
{
  return g_fileDecided && g_kept[0].decision && g_kept[0].decision->on && !g_fileKey.empty() &&
         g_fileDirectory == CSpecialProtocol::ProfileDirectory();
}

std::vector<Chosen> Choices(size_t& now, uint64_t& generation)
{
  int current = -1;
  std::optional<int> folder;
  std::vector<Chosen> choices = ChoicesInUse(current, generation, folder);
  std::shared_ptr<const Decision> decision;
  {
    std::unique_lock lock(g_lock);
    if (Decided() && generation == g_chosenGeneration)
      decision = g_kept[0].decision;
  }
  const auto settings = SettingsNow();
  if (choices.empty() || !decision || !settings)
    return {};
  // the one that the video has now, chosen by hand or by the conditions; none is the last of the list
  now = choices.size();
  const std::vector<Profile> profiles = Saved(*settings, nullptr);
  const auto index = static_cast<size_t>(decision->profile);
  if (decision->profile >= 0 && index < profiles.size())
    for (size_t i = 0; i < choices.size() && now == choices.size(); ++i)
      // (a copy of a rule has the entry of the first)
      if (const int at = ForcedOf(choices[i], profiles, nullptr, VariantOf);
          at >= 0 && profiles[static_cast<size_t>(at)] == profiles[index])
        now = i;
  choices.push_back(Chosen{true, {}});
  return choices;
}

Begun Begin(const Chosen& a, const Chosen& b, uint64_t generation, Route route)
{
  const auto settings = SettingsNow();
  if (!settings || !settings->GetSetting(SETTING_ON) || !settings->GetBool(SETTING_ON))
    return Begun::NO;
  unsigned int video = 0;
  Facts facts;
  std::shared_ptr<const Decision> before;
  {
    std::unique_lock lock(g_lock);
    if (!Decided() || generation != g_chosenGeneration)
      return Begun::NO;
    video = g_kept[0].video;
    facts = g_kept[0].facts;
    before = g_kept[0].decision;
  }
  // (two profiles are compared, not what was being tried over one)
  TRIAL::End("two profiles are compared");
  {
    std::unique_lock lock(g_lock);
    if (generation != g_chosenGeneration || g_kept[0].video != video)
      return Begun::NO;
    before = g_kept[0].decision;
  }
  const std::vector<Profile> profiles = Saved(*settings, nullptr);
  const auto current = [&settings](const std::string& id) { return CurrentOf(*settings, id); };
  const auto side = [&](const Chosen& chosen) -> Side
  {
    const int forced = ForcedOf(chosen, profiles, nullptr, VariantOf);
    if (forced == -1)
      return {};
    return {std::make_shared<const Decision>(Decide(
                facts, profiles, true, [&settings](const std::string& id, int value)
                { return ValidFor(*settings, id, value); }, current, forced)),
            chosen};
  };
  Side first = side(a), second = side(b);
  if (!first.decision || !second.decision)
    return Begun::NO;
  if (SamePicture(route, *first.decision, *second.decision, current))
    return Begun::SAME;
  const std::string text = ChosenText(first.chosen) + " and " + ChosenText(second.chosen);
  {
    Withdraw compared;
    std::unique_lock lock(g_lock);
    // (another film, choice or edit of the rules meanwhile)
    if (!Decided() || generation != g_chosenGeneration || g_kept[0].decision != before)
      return Begun::NO;
    auto shown = g_compare.Begin(video, before, std::move(first), std::move(second));
    if (!shown)
      return Begun::NO;
    g_kept[0].decision = std::move(shown);
    g_comparing = true;
    compared.changed = true;
  }
  CLog::Log(LOGINFO, "Picture profiles: {} are compared in this video", text);
  return Begun::YES;
}

void Switch()
{
  Withdraw compared;
  std::unique_lock lock(g_lock);
  if (auto shown = g_compare.Switch())
  {
    g_kept[0].decision = std::move(shown);
    compared.changed = true;
  }
}

void End(const char* why)
{
  if (!Active())
    return;
  bool ended = false;
  {
    Withdraw compared;
    std::unique_lock lock(g_lock);
    ended = compared.End();
  }
  if (ended)
    CLog::Log(LOGINFO,
              "Picture profiles: the comparison ended ({}): the video has the profile that it had",
              why);
}

bool Keep(bool second)
{
  Chosen chosen;
  uint64_t generation = 0;
  {
    std::unique_lock lock(g_lock);
    if (!g_compare.Active())
      return false;
    chosen = g_compare.Of(second).chosen;
    generation = g_chosenGeneration;
  }
  // (this ends the comparison, and decides the video again with the one chosen, before a picture is drawn)
  if (!ChooseForFile(chosen, generation))
  {
    End("the one chosen could not be kept");
    return false;
  }
#ifdef HAVE_DVBRIDGE
  DVBRIDGE::PictureProfileChanged();
#endif
  return true;
}
} // namespace COMPARE

std::shared_ptr<const Decision> DecisionOf(unsigned int video)
{
  std::unique_lock lock(g_lock);
  for (const Kept& k : g_kept)
    if (k.decision && k.video == video)
      return k.decision;
  return nullptr;
}

namespace
{
thread_local const Profile* t_asIf = nullptr;
}

CAsIf::CAsIf(const Profile& profile)
{
  t_asIf = &profile;
}

CAsIf::~CAsIf()
{
  t_asIf = nullptr;
}

std::optional<int> Override(const char* setting, unsigned int video)
{
  if (t_asIf && video != SETTINGS_SAVED)
  {
    const auto it = std::ranges::find(t_asIf->sets, setting, &Set::setting);
    const auto settings = SettingsNow();
    return it != t_asIf->sets.end() && settings && ValidFor(*settings, it->setting, it->value) ? std::optional(it->value)
                                                                                              : std::nullopt;
  }
  std::unique_lock lock(g_lock);
  if (video == SETTINGS_SAVED)
    return g_trial.Shows() ? ValueFor(*g_trial.Base(), setting) : std::nullopt;
  for (const Kept& k : g_kept)
    if (k.decision && k.video == video)
      return ValueFor(*k.decision, setting);
  return std::nullopt;
}

std::optional<PICTURE::Value> EffectiveValueOf(const CSetting& setting, unsigned int video)
{
  const std::optional<int> value = Override(setting.GetId().c_str(), video);
  if (!value)
    return PICTURE::ValueOf(setting);
  if (setting.GetType() == SettingType::Boolean)
    return PICTURE::Value{*value ? 1 : 0,
                          (*value != 0) == static_cast<const CSettingBool&>(setting).GetDefault()};
  if (setting.GetType() == SettingType::Integer)
    return PICTURE::Value{*value, *value == static_cast<const CSettingInt&>(setting).GetDefault()};
  return PICTURE::ValueOf(setting);
}

// ---- the editor

namespace
{
//! A string of the profiles (Estuary: the core id less 8000)
std::string Text(uint32_t id)
{
  return CGUIUtils::GetHadesString(id, id - 8000);
}

//! A label of a setting or of one of its options, as the settings window says it (with the strings of
//! Hades in Estuary)
std::string Label(int id)
{
  auto* gui = CServiceBroker::GetGUI();
  if (gui)
    if (const auto* window =
            gui->GetWindowManager().GetWindow<CGUIDialogSettingsBase>(WINDOW_SETTINGS_SYSTEM))
      return window->Localize(static_cast<uint32_t>(id));
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(static_cast<uint32_t>(id));
}

//! The name of a setting that a profile sets, in the editor: its label in the settings, but for the two
//! curves, which have the same label there, each in its own group
std::string SettingName(const CSettings& settings, const std::string& id)
{
  if (id == "videoscreen.hadesdvllcurve")
    return Text(60664);
  if (id == "videoscreen.hadesdvhdr10curve")
    return Text(60665);
  const std::shared_ptr<CSetting> s = settings.GetSetting(id);
  return s ? Label(s->GetLabel()) : id;
}

std::string FormatName(Format format)
{
  static const std::pair<Format, uint32_t> names[] = {
      {Format::ANY_HDR, 60586}, {Format::DV, 60587},    {Format::DV5, 60588},
      {Format::DV7, 60589},     {Format::DV8, 60636},   {Format::HDR10, 60637},
      {Format::HDR10PLUS, 60638}, {Format::HLG, 60639}};
  if (format == Format::SDR)
    return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(66527);
  for (const auto& [f, id] : names)
    if (f == format)
      return Text(id);
  return KeyOf(format).english;
}

std::string PeakName(const PeakRange& peak)
{
  if (peak.any)
    return Text(60640);
  if (peak.upTo == 0)
    return StringUtils::Format(Text(60645), peak.above);
  if (peak.above == 0)
    return StringUtils::Format(Text(60644), peak.upTo);
  return StringUtils::Format(Text(60646), peak.above, peak.upTo);
}

std::string DisplayName(const Display& display)
{
  if (display.any)
    return Text(60648);
  KODI::UTILS::DisplayIdentity id;
  id.maker = display.maker;
  std::string name = display.model.empty() ? id.MakerLetters() : display.model;
  return StringUtils::Format(Text(60649), name);
}

//! A value of a setting as the settings window says it: the label of its option, or the number with
//! the unit of its spinner ("400 cd/m2", "60 %")
std::string ValueName(const CSettings& settings, const std::string& id, int value)
{
  const std::shared_ptr<CSetting> s = settings.GetSetting(id);
  if (s && s->GetType() == SettingType::Boolean)
    return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(value ? 16041 : 351);
  if (s && s->GetType() == SettingType::Integer)
  {
    for (const TranslatableIntegerSettingOption& o :
         std::static_pointer_cast<CSettingInt>(s)->GetTranslatableOptions())
      if (o.value == value)
        return Label(o.label);
    for (const auto& [name, offered] : DynamicOptions(*std::static_pointer_cast<const CSettingInt>(s)))
      if (offered == value)
        return name;
    // (3.0: a slider, as the settings window writes it)
    if (std::dynamic_pointer_cast<const CSettingControlSlider>(s->GetControl()))
    {
      const auto si = std::static_pointer_cast<const CSettingInt>(s);
      return CGUIControlSliderSetting::GetText(s, value, si->GetMinimum(), si->GetStep(), si->GetMaximum(), nullptr);
    }
    const auto spinner = std::dynamic_pointer_cast<const CSettingControlSpinner>(s->GetControl());
    if (spinner && spinner->GetFormatLabel() > -1)
      return StringUtils::Format(Label(spinner->GetFormatLabel()), value);
  }
  return std::to_string(value);
}

//! These strings use Kodi's core translations, also with other skins.
std::string VideoLabel(uint32_t id)
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
}

std::string ScanName(Scan scan)
{
  return VideoLabel(scan == Scan::PROGRESSIVE ? 65835 : scan == Scan::INTERLACED ? 65836 : 65834);
}

//! ("3D" and "2D" are written the same in every language)
std::string ViewsName(Views views)
{
  return views == Views::IN_3D ? "3D" : views == Views::IN_2D ? "2D" : VideoLabel(65834);
}

std::string Summary(const Profile& p)
{
  const std::string sets = p.sets.size() == 1 ? Text(60652)
                                              : StringUtils::Format(Text(60651), p.sets.size());
  std::string format = FormatName(p.format);
  if (p.video.width || p.video.height)
    format += " " + (p.video.width ? std::to_string(p.video.width) : "*") + "×" +
              (p.video.height ? std::to_string(p.video.height) : "*");
  if (p.video.milliFps)
    format += " " + RateText(p.video.milliFps) + " fps";
  if (p.video.scan != Scan::UNSPECIFIED)
    format += " " + ScanName(p.video.scan);
  if (p.video.views != Views::UNSPECIFIED)
    format += " " + ViewsName(p.video.views);
  return StringUtils::Format(Text(60650), p.name, format, PeakName(p.peak), DisplayName(p.display),
                             sets);
}

// A modal dialog may run a profile change before it returns. Kodi reuses CSettings
// and can even reopen the same directory. SetProfilePath publishes a new identity
// each time. Keep the identity, not the path, for the lifetime of the editor.
std::shared_ptr<const std::string> EditingDirectory()
{
  auto* gui = CServiceBroker::GetGUI();
  if (!gui || gui->GetWindowManager().IsSwitchingProfile() ||
      gui->GetWindowManager().GetActiveWindow() == WINDOW_LOGIN_SCREEN)
    return {};
  return CSpecialProtocol::ProfileDirectory();
}

struct Editor
{
  const std::shared_ptr<const std::string> directory{EditingDirectory()};
  const std::shared_ptr<CSettings> settings{SettingsNow()};

  bool Current() const
  {
    return directory && directory == EditingDirectory() && settings &&
           settings == SettingsNow();
  }
};

//! A choice in Kodi's list dialog; -1 where none was made (the dialog closed otherwise too). It opens on the value
//! there is now (selected), or on a row without marking it (focused)
int Choose(const std::string& heading,
           const std::vector<std::string>& items,
           int selected = -1,
           int focused = 0)
{
  auto* gui = CServiceBroker::GetGUI();
  auto* dialog =
      gui ? gui->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT) : nullptr;
  if (!dialog)
    return -1;
  dialog->Reset();
  dialog->SetHeading(CVariant{heading});
  for (const std::string& item : items)
    dialog->Add(item);
  if (selected >= 0)
    dialog->SetSelected(selected);
  dialog->SetFocusedRow(focused);
  const auto directory = EditingDirectory();
  if (!directory)
    return -1;
  dialog->Open();
  if (directory != EditingDirectory() || !dialog->IsConfirmed())
    return -1;
  return dialog->GetSelectedItem();
}

void Tell(const std::string& text, const std::string& heading = Text(60570))
{
  HELPERS::ShowOKDialogText(CVariant{heading}, CVariant{text});
}

//! What the editor says of a name that a profile cannot have: of '[' and ']', that Kodi reads them as
//! formatting (ValidName())
std::string NameRefusal(const std::string& name)
{
  return name.find_first_of("[]") != std::string::npos ? CGUIUtils::GetHadesString(63101, 57751)
                                                        : Text(60653);
}

//! A whole number typed on the numeric dialog, from `low` to `high`; nothing where none was typed, or
//! another (which is said)
std::optional<int> AskNumber(const std::string& heading, int low, int high, int now)
{
  std::string typed = now > 0 ? std::to_string(now) : "";
  const auto directory = EditingDirectory();
  if (!directory || !CGUIDialogNumeric::ShowAndGetNumber(typed, heading) ||
      directory != EditingDirectory())
    return std::nullopt;
  const std::optional<int> value = DETAIL::Number(typed, high);
  if (!value || *value < low)
  {
    Tell(Text(60653));
    return std::nullopt;
  }
  return value;
}

bool Save(const Editor& editor, const std::vector<Profile>& profiles)
{
  if (!editor.Current())
    return false;
  CSettings& settings = *editor.settings;
  const std::string text = Serialize(profiles);
  // (what the editor makes is read back before it is kept: never a text that the profiles refuse)
  const std::optional<std::vector<Profile>> back = Parse(text);
  if (!back || *back != profiles || !settings.SetString(SETTING_TEXT, text))
  {
    if (editor.Current())
      Tell(Text(60653));
    return false;
  }
  return true;
}

bool ChooseFormat(Format& format)
{
  std::vector<std::string> items;
  int selected = 0;
  for (size_t i = 0; i < Formats().size(); ++i)
  {
    items.push_back(FormatName(Formats()[i].format));
    if (Formats()[i].format == format)
      selected = static_cast<int>(i);
  }
  const int chosen = Choose(Text(60674), items, selected);
  if (chosen < 0)
    return false;
  format = Formats()[static_cast<size_t>(chosen)].format;
  return true;
}

bool ChoosePeak(PeakRange& peak)
{
  const std::vector<std::string> items{Text(60640), Text(60641), Text(60642), Text(60643)};
  const int selected = peak.any ? 0 : peak.upTo == 0 ? 2 : peak.above == 0 ? 1 : 3;
  const int chosen = Choose(Text(60675), items, selected);
  PeakRange next;
  switch (chosen)
  {
    case 0:
      break;
    case 1:
    {
      const auto upTo = AskNumber(Text(60647), 1, MAX_PEAK, peak.upTo);
      if (!upTo)
        return false;
      next = {false, 0, *upTo};
      break;
    }
    case 2:
    {
      const auto above = AskNumber(Text(60666), 1, MAX_PEAK - 1, peak.above);
      if (!above)
        return false;
      next = {false, *above, 0};
      break;
    }
    case 3:
    {
      const auto above = AskNumber(Text(60662), 0, MAX_PEAK - 1, peak.above);
      if (!above)
        return false;
      const auto upTo = AskNumber(Text(60663), *above + 1, MAX_PEAK, peak.upTo);
      if (!upTo)
        return false;
      next = {false, *above, *upTo};
      break;
    }
    default:
      return false;
  }
  peak = next;
  return true;
}

bool ChooseDisplay(Display& display)
{
  const KODI::UTILS::DisplayIdentity now = KODI::UTILS::CDrivenDisplay::Get();
  Display here;
  if (now.Known())
    here = {false, now.maker, now.product, now.model.substr(0, MAX_NAME)};
  std::vector<std::string> items{Text(60648)};
  if (!here.any)
    items.push_back(DisplayName(here));
  const int chosen = Choose(Text(60676), items, display.any ? 0 : 1);
  if (chosen < 0)
    return false;
  // (a display name that the text cannot keep is left out: the maker and the product still say it)
  if (chosen == 1 && !DETAIL::Decode(DETAIL::Encode(here.model)))
    here.model.clear();
  display = chosen == 1 ? here : Display{};
  return true;
}

//! A dimension may be limited on its own. For example, 3840 pixels wide includes cropped films.
bool ChooseSize(unsigned int& pixels, bool width)
{
  const std::string heading = VideoLabel(width ? 65830 : 65831);
  static constexpr std::array<unsigned int, 7> widths{720, 1280, 1920, 2560, 3840, 4096, 7680};
  static constexpr std::array<unsigned int, 7> heights{480, 576, 720, 1080, 1440, 2160, 4320};
  const auto& sizes = width ? widths : heights;
  std::vector<std::string> items{VideoLabel(65834)};
  int selected = 0;
  for (const auto size : sizes)
  {
    if (pixels == size)
      selected = static_cast<int>(items.size());
    items.push_back(std::to_string(size));
  }
  if (pixels && !selected)
    selected = static_cast<int>(items.size());
  items.push_back(CGUIUtils::GetHadesString(61135, 52615));
  const int chosen = Choose(heading, items, selected);
  if (chosen < 0 || static_cast<size_t>(chosen) >= items.size())
    return false;
  if (static_cast<size_t>(chosen) == items.size() - 1)
  {
    const auto typed = AskNumber(heading, 1, MAX_PIXELS, static_cast<int>(pixels));
    if (!typed)
      return false;
    pixels = static_cast<unsigned int>(*typed);
  }
  else
    pixels = chosen ? sizes[static_cast<size_t>(chosen - 1)] : 0;
  return true;
}

bool ChooseRate(int& milliFps)
{
  std::vector<std::string> items;
  int selected = 0;
  for (const int rate : PLAYBACK_RATES)
  {
    if (milliFps == rate)
      selected = static_cast<int>(items.size());
    items.push_back(rate ? RateText(rate) : VideoLabel(65834));
  }
  const int chosen = Choose(VideoLabel(65832), items, selected);
  if (chosen < 0 || static_cast<size_t>(chosen) >= PLAYBACK_RATES.size())
    return false;
  milliFps = PLAYBACK_RATES[static_cast<size_t>(chosen)];
  return true;
}

bool ChooseScan(Scan& scan)
{
  const int chosen = Choose(VideoLabel(65833), {ScanName(Scan::UNSPECIFIED), ScanName(Scan::PROGRESSIVE),
                                                ScanName(Scan::INTERLACED)},
                            static_cast<int>(scan));
  if (chosen < 0 || chosen > static_cast<int>(Scan::INTERLACED))
    return false;
  scan = static_cast<Scan>(chosen);
  return true;
}

bool ChooseViews(Views& views)
{
  const int chosen =
      Choose(VideoLabel(66989), {ViewsName(Views::UNSPECIFIED), ViewsName(Views::IN_2D), ViewsName(Views::IN_3D)},
             static_cast<int>(views));
  if (chosen < 0 || chosen > static_cast<int>(Views::IN_3D))
    return false;
  views = static_cast<Views>(chosen);
  return true;
}

//! At most this many values of a number on a step are offered as a list (ChooseValue())
constexpr int STEPPED_LIST = 32;

//! A value for a setting from those it offers; nothing where none was chosen
std::optional<int> ChooseValue(const CSettings& settings, const std::string& id, int now)
{
  const std::shared_ptr<CSetting> s = settings.GetSetting(id);
  if (!s)
    return std::nullopt;
  if (s->GetType() == SettingType::Boolean)
  {
    const int chosen = Choose(SettingName(settings, id), {ValueName(settings, id, 0), ValueName(settings, id, 1)},
                              now ? 1 : 0);
    return chosen < 0 ? std::nullopt : std::optional<int>(chosen);
  }
  if (s->GetType() != SettingType::Integer)
    return std::nullopt;
  const auto si = std::static_pointer_cast<CSettingInt>(s);
  const TranslatableIntegerSettingOptions& options = si->GetTranslatableOptions();
  if (!options.empty())
  {
    std::vector<std::string> items;
    int selected = 0;
    for (size_t i = 0; i < options.size(); ++i)
    {
      items.push_back(Label(options[i].label));
      if (options[i].value == now)
        selected = static_cast<int>(i);
    }
    const int chosen = Choose(SettingName(settings, id), items, selected);
    return chosen < 0 ? std::nullopt : std::optional<int>(options[static_cast<size_t>(chosen)].value);
  }
  if (const auto offered = DynamicOptions(*si); !offered.empty())
  {
    std::vector<std::string> items;
    int selected = 0;
    for (const auto& [name, v] : offered)
    {
      if (v == now)
        selected = static_cast<int>(items.size());
      items.push_back(name);
    }
    const int chosen = Choose(SettingName(settings, id), items, selected);
    return chosen < 0 ? std::nullopt : std::optional<int>(offered[static_cast<size_t>(chosen)].second);
  }
  // (a number from its minimum to its maximum, on its step: a list where it has a few of them, as the
  // settings window steps through them, such as where brighter than mastered starts and how much of
  // its rise it gives; else typed, such as the black lifted)
  const int step = std::max(si->GetStep(), 1);
  const int count = (si->GetMaximum() - si->GetMinimum()) / step + 1;
  // (3.0: and always where it can be under zero, which cannot be typed on a remote)
  if ((step > 1 && count >= 2 && count <= STEPPED_LIST) || si->GetMinimum() < 0)
  {
    std::vector<std::string> items;
    int selected = 0;
    for (int i = 0; i < count; ++i)
    {
      const int v = si->GetMinimum() + i * step;
      items.push_back(ValueName(settings, id, v));
      if (v == now)
        selected = i;
    }
    const int chosen = Choose(SettingName(settings, id), items, selected);
    return chosen < 0 ? std::nullopt : std::optional<int>(si->GetMinimum() + chosen * step);
  }
  const auto value = AskNumber(StringUtils::Format("{} ({}-{})", SettingName(settings, id), si->GetMinimum(),
                                                   si->GetMaximum()),
                               si->GetMinimum(), si->GetMaximum(), now);
  if (!value || !ValidFor(settings, id, *value))
  {
    if (value)
      Tell(Text(60653));
    return std::nullopt;
  }
  return value;
}

//! A setting that the profile does not set yet, and its value; false where none was chosen
bool AddSetting(const CSettings& settings, Profile& p)
{
  if (p.sets.size() >= MAX_SETTINGS)
  {
    Tell(StringUtils::Format(Text(60655), MAX_SETTINGS));
    return false;
  }
  std::vector<std::string> ids;
  std::vector<std::string> items;
  for (const std::string& id : Settings())
  {
    bool set = false;
    for (const Set& s : p.sets)
      set = set || s.setting == id;
    if (set || !CurrentOf(settings, id))
      continue;
    ids.push_back(id);
    items.push_back(SettingName(settings, id));
  }
  if (ids.empty())
    return false;
  const int chosen = Choose(Text(60584), items);
  if (chosen < 0)
    return false;
  const std::string& id = ids[static_cast<size_t>(chosen)];
  const std::optional<int> value = ChooseValue(settings, id, CurrentOf(settings, id).value_or(0));
  if (!value)
    return false;
  p.sets.push_back({id, *value});
  return true;
}

//! \return where the profile is now, for the list to open on it
size_t EditProfile(const Editor& editor, std::vector<Profile>& profiles, size_t index)
{
  CSettings& settings = *editor.settings;
  int row = 0; // the one just used: the next change is most often beside it
  while (editor.Current() && index < profiles.size())
  {
    Profile& p = profiles[index];
    std::vector<std::string> items{StringUtils::Format(Text(60577), p.name),
                                   StringUtils::Format(Text(60578), FormatName(p.format)),
                                   StringUtils::Format(Text(60579), PeakName(p.peak)),
                                   StringUtils::Format(Text(60580), DisplayName(p.display))};
    const auto pixels = [](unsigned int n) { return n ? std::to_string(n) : VideoLabel(65834); };
    items.push_back(VideoLabel(65830) + ": " + pixels(p.video.width));
    items.push_back(VideoLabel(65831) + ": " + pixels(p.video.height));
    items.push_back(VideoLabel(65832) + ": " +
                    (p.video.milliFps ? RateText(p.video.milliFps) : VideoLabel(65834)));
    items.push_back(VideoLabel(65833) + ": " + ScanName(p.video.scan));
    items.push_back(VideoLabel(66989) + ": " + ViewsName(p.video.views));
    const int settingsAt = static_cast<int>(items.size());
    for (const Set& s : p.sets)
      items.push_back(SettingName(settings, s.setting) + ": " + ValueName(settings, s.setting, s.value));
    const int addAt = static_cast<int>(items.size());
    items.push_back(Text(60584));
    const int upAt = index > 0 ? static_cast<int>(items.size()) : -1;
    if (upAt >= 0)
      items.push_back(Text(60582));
    const int removeAt = static_cast<int>(items.size());
    items.push_back(Text(60583));
    const int chosen = Choose(p.name, items, -1, row);
    if (chosen < 0)
      return index;
    row = chosen;
    Profile next = p;
    bool changed = false;
    if (chosen == 0)
    {
      std::string name = next.name;
      if (CGUIKeyboardFactory::ShowAndGetInput(name, CVariant{Text(60581)}, false) &&
          editor.Current())
      {
        StringUtils::Trim(name);
        if (!ValidName(name) || !DETAIL::Decode(DETAIL::Encode(name)))
          Tell(NameRefusal(name));
        else
        {
          next.name = name;
          changed = true;
        }
      }
    }
    else if (chosen == 1)
      changed = ChooseFormat(next.format);
    else if (chosen == 2)
      changed = ChoosePeak(next.peak);
    else if (chosen == 3)
      changed = ChooseDisplay(next.display);
    else if (chosen == 4)
      changed = ChooseSize(next.video.width, true);
    else if (chosen == 5)
      changed = ChooseSize(next.video.height, false);
    else if (chosen == 6)
      changed = ChooseRate(next.video.milliFps);
    else if (chosen == 7)
      changed = ChooseScan(next.video.scan);
    else if (chosen == 8)
      changed = ChooseViews(next.video.views);
    else if (chosen >= settingsAt && chosen < addAt)
    {
      const size_t at = static_cast<size_t>(chosen - settingsAt);
      const int what = Choose(SettingName(settings, next.sets[at].setting), {Text(60658), Text(60585)});
      if (what == 0)
      {
        const auto value = ChooseValue(settings, next.sets[at].setting, next.sets[at].value);
        if (value)
        {
          next.sets[at].value = *value;
          changed = true;
        }
      }
      else if (what == 1)
      {
        if (next.sets.size() == 1)
          Tell(Text(60659));
        else
        {
          next.sets.erase(next.sets.begin() + static_cast<std::ptrdiff_t>(at));
          changed = true;
        }
      }
    }
    else if (chosen == addAt)
      changed = AddSetting(settings, next);
    else if (chosen == upAt)
    {
      std::vector<Profile> moved = profiles;
      std::swap(moved[index], moved[index - 1]);
      if (Save(editor, moved))
      {
        profiles = std::move(moved);
        // (at the top there is nothing more to move: "Remove" is in that place then)
        if (--index == 0)
          row = 0;
      }
      continue;
    }
    else if (chosen == removeAt)
    {
      if (HELPERS::ShowYesNoDialogText(CVariant{Text(60570)},
                                       CVariant{StringUtils::Format(Text(60656), p.name)}) !=
          HELPERS::DialogResponse::CHOICE_YES)
        continue;
      std::vector<Profile> fewer = profiles;
      fewer.erase(fewer.begin() + static_cast<std::ptrdiff_t>(index));
      if (Save(editor, fewer))
        profiles = std::move(fewer);
      return index;
    }
    if (changed)
    {
      std::vector<Profile> saved = profiles;
      saved[index] = next;
      if (Save(editor, saved))
        profiles = std::move(saved);
    }
  }
  return index;
}

//! A new profile: its videos, peak, display and first setting, then its name
void AddProfile(const Editor& editor, std::vector<Profile>& profiles)
{
  if (profiles.size() >= MAX_PROFILES)
  {
    Tell(StringUtils::Format(Text(60654), MAX_PROFILES));
    return;
  }
  Profile p;
  p.name = StringUtils::Format(Text(60657), profiles.size() + 1);
  if (!ValidName(p.name) || !DETAIL::Decode(DETAIL::Encode(p.name)))
    p.name = "Profile " + std::to_string(profiles.size() + 1);
  if (!ChooseFormat(p.format) || !ChoosePeak(p.peak) || !ChooseDisplay(p.display) ||
      !AddSetting(*editor.settings, p))
    return;
  std::string name = p.name;
  if (CGUIKeyboardFactory::ShowAndGetInput(name, CVariant{Text(60581)}, false) && editor.Current())
  {
    StringUtils::Trim(name);
    if (ValidName(name) && DETAIL::Decode(DETAIL::Encode(name)))
      p.name = name;
    else if (!name.empty())
      Tell(NameRefusal(name)); // (the profile keeps the name it was offered)
  }
  std::vector<Profile> more = profiles;
  more.push_back(std::move(p));
  if (Save(editor, more))
    profiles = std::move(more);
}

// ---- the profiles in a file of their own (settings/HadesProfilesFile.h)

//! A string of the profiles in a file (the same number in Estuary)
std::string FileText(uint32_t id)
{
  return CGUIUtils::GetHadesString(id, id);
}

//! The copy of the profiles before the last import, in the profile folder of Kodi (in /storage)
std::string BackupPath()
{
  return CSpecialProtocol::TranslatePath(std::string("special://profile/") + FILES::BACKUP_NAME);
}

//! The places a file is chosen in: the local ones (the folders of /storage, which Samba shares where it
//! is on) and the removable drives; not the network, where a link cannot be told from a file
std::vector<CMediaSource> LocalShares()
{
  std::vector<CMediaSource> shares;
  CServiceBroker::GetMediaManager().GetLocalDrives(shares);
  CServiceBroker::GetMediaManager().GetRemovableDrives(shares);
  return shares;
}

//! A question whose answer is no unless yes is chosen: no, back, and the dialog closed by anything else
FILES::Answer AskYesNo(const std::string& text)
{
  const auto directory = EditingDirectory();
  if (!directory)
    return FILES::Answer::NO;
  const auto reply = HELPERS::ShowYesNoDialogText(CVariant{Text(60570)}, CVariant{text});
  return directory == EditingDirectory() && reply == HELPERS::DialogResponse::CHOICE_YES
             ? FILES::Answer::YES
             : FILES::Answer::NO;
}

std::string RefusalText(FILES::Refusal refusal)
{
  switch (refusal)
  {
    case FILES::Refusal::TOO_LARGE:
      return FileText(60789);
    case FILES::Refusal::LINK:
      return FileText(60790);
    case FILES::Refusal::NOT_REGULAR:
      return FileText(60791);
    case FILES::Refusal::NOT_PROFILES:
      return FileText(60793);
    case FILES::Refusal::EMPTY:
      return FileText(60794);
    default:
      return FileText(60792);
  }
}

FILES::Valid ValidIn(const CSettings& settings)
{
  return [&settings](const std::string& id, int value) { return ValidFor(settings, id, value); };
}

void ExportProfiles(const Editor& editor, const std::vector<Profile>& profiles)
{
  if (profiles.empty())
  {
    Tell(FileText(60799));
    return;
  }
  std::string folder;
  if (!CGUIDialogFileBrowser::ShowAndGetDirectory(LocalShares(), FileText(60784), folder, true) ||
      !editor.Current())
    return;
  const std::string local = CSpecialProtocol::TranslatePath(folder);
  const CDateTime now = CDateTime::GetCurrentDateTime();
  const FILES::Result result =
      FILES::Export(local, profiles, now.GetYear(), now.GetMonth(), now.GetDay());
  if (result.outcome != FILES::Outcome::DONE)
  {
    CLog::Log(LOGWARNING, "Picture profiles: they could not be exported to {}", local);
    Tell(FileText(60786));
    return;
  }
  CLog::Log(LOGINFO, "Picture profiles: {} exported to {}", profiles.size(), result.path);
  Tell(StringUtils::Format(FileText(60785), result.path));
}

void ImportProfiles(const Editor& editor, std::vector<Profile>& profiles)
{
  CSettings& settings = *editor.settings;
  std::string path;
  if (!CGUIDialogFileBrowser::ShowAndGetFile(LocalShares(), ".txt", FileText(60787), path) ||
      !editor.Current())
    return;
  const std::string local = CSpecialProtocol::TranslatePath(path);
  const std::string current =
      settings.GetSetting(SETTING_TEXT) ? settings.GetString(SETTING_TEXT) : std::string();
  const size_t before = profiles.size();
  const FILES::Result result = FILES::Import(
      local, BackupPath(), current, ValidIn(settings),
      [before](const std::vector<Profile>& read)
      {
        // the names of the profiles that the file brings, on one line ("Night, Room")
        std::string names;
        for (const Profile& p : read)
          names += (names.empty() ? "" : ", ") + p.name;
        return AskYesNo(StringUtils::Format(FileText(60795), before, read.size(), names));
      },
      [&editor](const std::vector<Profile>& read) { return Save(editor, read); },
      [&editor, &settings](const std::string& previous)
      {
        if (!editor.Current())
          return false;
        return settings.SetString(SETTING_TEXT, previous) && settings.GetString(SETTING_TEXT) == previous;
      });
  if (!editor.Current())
    return;
  switch (result.outcome)
  {
    case FILES::Outcome::REFUSED:
      CLog::Log(LOGWARNING, "Picture profiles: {} is not imported: {}", local, result.read.why);
      Tell(StringUtils::Format(FileText(60788), RefusalText(result.read.refusal)));
      break;
    case FILES::Outcome::DECLINED:
      CLog::Log(LOGINFO, "Picture profiles: the {} profiles of {} were not taken (not confirmed)",
                result.read.profiles.size(), local);
      break;
    case FILES::Outcome::DONE:
      profiles = result.read.profiles;
      CLog::Log(LOGINFO,
                "Picture profiles: {} profiles imported from {} in place of {}; those are kept in {} "
                "until they are brought back or another import replaces them",
                profiles.size(), local, before, BackupPath());
      Tell(FileText(60796));
      break;
    case FILES::Outcome::FAILED:
      if (result.restorationFailed)
      {
        profiles = Saved(settings, nullptr);
        CLog::Log(LOGERROR, "Picture profiles: failed to install Undo and restore the previous profiles. "
                            "Recovery copy: {}",
                  result.path.empty() ? "unavailable" : result.path);
        Tell(VideoLabel(65837));
        break;
      }
      CLog::Log(LOGWARNING, "Picture profiles: the profiles of {} could not be taken; nothing changed",
                local);
      if (!result.notSaved)
        Tell(FileText(60786));
      break;
  }
}

void UndoImport(const Editor& editor, std::vector<Profile>& profiles)
{
  CSettings& settings = *editor.settings;
  const FILES::Result result = FILES::Undo(
      BackupPath(), ValidIn(settings),
      [](const std::vector<Profile>& kept)
      { return AskYesNo(StringUtils::Format(FileText(60797), kept.size())); },
      [&editor](const std::vector<Profile>& kept) { return Save(editor, kept); });
  if (!editor.Current())
    return;
  switch (result.outcome)
  {
    case FILES::Outcome::REFUSED:
      CLog::Log(LOGWARNING, "Picture profiles: the copy before the last import is not read ({})",
                result.read.why);
      Tell(StringUtils::Format(FileText(60788), RefusalText(result.read.refusal)));
      break;
    case FILES::Outcome::DONE:
      profiles = result.read.profiles;
      CLog::Log(LOGINFO, "Picture profiles: the {} profiles before the last import are back",
                profiles.size());
      Tell(FileText(60798));
      break;
    default:
      break;
  }
}

// Only the three manual display peaks use the same scale. The HDR10 metadata limit,
// SDR white and GUI brightness describe different things, even if the numbers fit.
struct DisplayPeak
{
  std::string id;
  int nits;
};

std::optional<int> SavedPeak(const CSettings& settings, const std::string& id)
{
  const auto setting = settings.GetSetting(id);
  if (!setting || setting->GetId() != id || setting->GetType() != SettingType::Integer ||
      !setting->MeetsRequirements() || !setting->IsVisible())
    return std::nullopt;
  const auto number = std::static_pointer_cast<CSettingInt>(setting);
  const int value = number->GetValue();
  if (number->GetMinimum() != 40 || number->GetMaximum() != 4000 || number->GetStep() != 10 ||
      !number->GetTranslatableOptions().empty() || !ValidFor(settings, id, value))
    return std::nullopt;
  return value;
}

std::vector<DisplayPeak> PeaksToCopy(const CSettings& settings)
{
  std::vector<DisplayPeak> peaks;
  for (const char* id : {CSettings::SETTING_VIDEOSCREEN_HADESDVLLPEAK,
                         CSettings::SETTING_VIDEOSCREEN_HADESDVCM40PEAK,
                         CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10PEAK})
  {
    if (const auto value = SavedPeak(settings, id))
      peaks.push_back({id, *value});
  }
  if (peaks.size() < 2 || std::all_of(peaks.begin(), peaks.end(), [&](const DisplayPeak& p)
                                    { return p.nits == peaks.front().nits; }))
    return {};
  return peaks;
}

std::string PeakLabel(const CSettings& settings, const DisplayPeak& peak)
{
  // This value is also used for HDR10 and HDR10+ mapped to the display.
  if (peak.id == CSettings::SETTING_VIDEOSCREEN_HADESDVHDR10PEAK)
    return Label(59823) + " / " + Label(64553);
  return SettingName(settings, peak.id);
}

//! "Copy peak brightness", beside the settings that hold one
void CopyPeak()
{
  const Editor editor;
  if (!editor.Current())
    return;
  CSettings& settings = *editor.settings;
  const std::vector<DisplayPeak> peaks = PeaksToCopy(settings);
  if (peaks.empty())
  {
    Tell(VideoLabel(66633), FileText(60805));
    return;
  }
  const auto choose = [&](const std::string& title, const DisplayPeak* from) -> const DisplayPeak*
  {
    std::vector<const DisplayPeak*> choices;
    std::vector<std::string> items;
    for (const auto& peak : peaks)
    {
      if (from && peak.nits == from->nits)
        continue;
      choices.push_back(&peak);
      items.push_back(PeakLabel(settings, peak) + " (" + ValueName(settings, peak.id, peak.nits) + ")");
    }
    const int at = Choose(title, items);
    return at >= 0 && static_cast<size_t>(at) < choices.size() && editor.Current()
               ? choices[static_cast<size_t>(at)]
               : nullptr;
  };
  const auto* source = choose(FileText(60806), nullptr);
  if (!source)
    return;
  const auto* target = choose(FileText(60807), source);
  if (!target)
    return;

  // Copy the saved cd/m², before any conversion to PQ. Leave each mode and its switches alone.
  const auto unchanged = [&]
  {
    return SavedPeak(settings, source->id) == source->nits &&
           SavedPeak(settings, target->id) == target->nits &&
           ValidFor(settings, target->id, source->nits);
  };
  if (!unchanged())
  {
    Tell(Text(60653), FileText(60805));
    return;
  }
  const std::string message = StringUtils::Format(
      FileText(60808), PeakLabel(settings, *target), ValueName(settings, target->id, target->nits),
      ValueName(settings, target->id, source->nits));
  const auto answer = HELPERS::ShowYesNoDialogText(CVariant{FileText(60805)}, CVariant{message},
                                                    CVariant{VideoLabel(222)}, CVariant{VideoLabel(115)});
  if (answer != HELPERS::DialogResponse::CHOICE_YES || !editor.Current())
    return;
  const bool saved = unchanged() && settings.SetInt(target->id, source->nits);
  if (editor.Current() && (!saved || settings.GetInt(target->id) != source->nits))
    Tell(Text(60653), FileText(60805));
}

void Edit()
{
  const Editor editor;
  if (!editor.Current())
    return;
  std::string why;
  std::vector<Profile> profiles = Saved(*editor.settings, &why);
  if (!why.empty())
    Tell(Text(60660));
  size_t row = 0;
  while (editor.Current())
  {
    std::vector<std::string> items;
    for (const Profile& p : profiles)
      items.push_back(Summary(p));
    items.push_back(Text(60575));
    // Hades (2.0): the profiles in a file of their own (HadesProfilesFile.h)
    items.push_back(FileText(60781));
    items.push_back(FileText(60782));
    const bool undo = FILES::HasBackup(BackupPath());
    if (undo)
      items.push_back(FileText(60783));
    const int chosen = Choose(Text(60570), items, -1, static_cast<int>(row));
    if (chosen < 0 || static_cast<size_t>(chosen) >= items.size() || !editor.Current())
      return;
    const size_t at = static_cast<size_t>(chosen);
    row = at;
    if (at < profiles.size())
      row = EditProfile(editor, profiles, at);
    else if (at == profiles.size())
      AddProfile(editor, profiles);
    else if (at == profiles.size() + 1)
      ExportProfiles(editor, profiles);
    else if (at == profiles.size() + 2)
      ImportProfiles(editor, profiles);
    else if (undo)
      UndoImport(editor, profiles);
  }
}
} // namespace

CProfilesSettings& CProfilesSettings::GetInstance()
{
  static CProfilesSettings instance;
  return instance;
}

namespace TRIAL
{
namespace
{
//! (under g_lock) the video of now was decided, for this account, and nobody compares two profiles at the TV
bool Can()
{
  return g_fileDecided && g_kept[0].decision && g_kept[0].video && !g_compare.Active() &&
         g_fileDirectory == CSpecialProtocol::ProfileDirectory();
}

CTrial::Current Currently(const std::shared_ptr<CSettings>& settings)
{
  return [settings](const std::string& id) { return CurrentOf(*settings, id); };
}

//! The video decided again, with the profiles as they are now
void DecideAgain()
{
  unsigned int video = 0;
  Facts facts;
  uint64_t generation = 0;
  {
    std::unique_lock lock(g_lock);
    if (!Can())
      return;
    video = g_kept[0].video;
    facts = g_kept[0].facts;
    generation = g_chosenGeneration;
  }
  DecideProfile(video, facts, generation);
#ifdef HAVE_DVBRIDGE
  DVBRIDGE::PictureProfileChanged();
#endif
}
} // namespace

Now State()
{
  std::unique_lock lock(g_lock);
  return {Can(), g_trial.Held(), g_trial.Values()};
}

std::optional<int> Own(const std::string& id)
{
  const auto settings = SettingsNow();
  if (!settings || !IsProfileSetting(id))
    return std::nullopt;
  std::unique_lock lock(g_lock);
  return CTrial::Own(g_trial.Shows() ? g_trial.Base() : Can() ? g_kept[0].decision : nullptr, id, Currently(settings));
}

bool Put(const std::vector<Set>& values)
{
  const auto settings = SettingsNow();
  if (!settings || !std::ranges::all_of(values, [&](const Set& s)
                                        { return IsProfileSetting(s.setting) && ValidFor(*settings, s.setting, s.value); }))
    return false;
  Withdraw changed;
  std::unique_lock lock(g_lock);
  if (!Can())
    return false;
  if (const auto shown = g_trial.Put(g_kept[0].decision, values, Currently(settings)))
    g_kept[0].decision = shown;
  changed.changed = true;
  return true;
}

bool Hold(bool held)
{
  const auto settings = SettingsNow();
  Withdraw changed;
  std::unique_lock lock(g_lock);
  if (!settings || !Can())
    return false;
  const auto shown = g_trial.Hold(held, g_kept[0].decision, Currently(settings));
  if (!shown)
    return g_trial.Held() == held && held;
  g_kept[0].decision = shown;
  changed.changed = true;
  return true;
}

void End(const char* why)
{
  bool ended = false;
  {
    Withdraw changed;
    std::unique_lock lock(g_lock);
    ended = changed.EndTrial();
  }
  if (ended)
    CLog::Log(LOGINFO, "Picture profiles: what was being tried in this video is over ({}): it has its own values", why);
}

Kept KeepInProfile()
{
  std::vector<Profile> profiles = LIST::All();
  std::vector<Set> values;
  size_t at = 0;
  {
    std::unique_lock lock(g_lock);
    const auto base = g_trial.Base();
    if (!g_trial.Active() || !base || base->profile < 0 || static_cast<size_t>(base->profile) >= profiles.size() ||
        profiles[static_cast<size_t>(base->profile)].name != base->name)
      return Kept::NO;
    at = static_cast<size_t>(base->profile);
    values = g_trial.Values();
  }
  auto& sets = profiles[at].sets;
  for (const Set& value : values)
    if (const auto it = std::ranges::find(sets, value.setting, &Set::setting); it != sets.end())
      it->value = value.value;
    else
      sets.push_back(value);
  if (sets.size() > MAX_SETTINGS || !LIST::Replace(profiles))
    return Kept::FULL;
  // (the profile gives them by itself then, and the trial ends where nothing of it is left)
  DecideAgain();
  End("kept in the profile");
  return Kept::YES;
}

Kept KeepAsNew(const std::string& name)
{
  const auto settings = SettingsNow();
  std::vector<Profile> profiles = LIST::All();
  if (!settings || !ValidName(name) || !DETAIL::Decode(DETAIL::Encode(name)) ||
      std::ranges::any_of(profiles, [&](const Profile& p) { return p.name == name; }))
    return Kept::NAME;
  if (profiles.size() >= MAX_PROFILES)
    return Kept::FULL;
  Profile made;
  made.name = name;
  uint64_t generation = 0;
  {
    std::unique_lock lock(g_lock);
    if (!g_trial.Active() || !Can())
      return Kept::NO;
    // (what the profile of now gives stays too: the picture that is saved is the one that is seen)
    for (const Applied& a : g_trial.Base()->applied)
      made.sets.push_back({a.setting, a.value});
    for (const Set& value : g_trial.Values())
      if (const auto it = std::ranges::find(made.sets, value.setting, &Set::setting); it != made.sets.end())
        it->value = value.value;
      else
        made.sets.push_back(value);
    switch (g_kept[0].facts.kind)
    {
      case Kind::DV5:
      case Kind::DV7:
      case Kind::DV8:
      case Kind::DV_OTHER:
        made.format = Format::DV;
        break;
      case Kind::HDR10:
        made.format = Format::HDR10;
        break;
      case Kind::HDR10PLUS:
        made.format = Format::HDR10PLUS;
        break;
      case Kind::HLG:
        made.format = Format::HLG;
        break;
      case Kind::SDR:
        made.format = Format::SDR;
        break;
      default:
        break;
    }
    generation = g_chosenGeneration;
  }
  profiles.push_back(made);
  if (!LIST::Replace(profiles))
    return Kept::FULL;
  if (settings->GetSetting(SETTING_ON) && !settings->GetBool(SETTING_ON))
    settings->SetBool(SETTING_ON, true);
  if (!ChooseForFile(Chosen{false, name}, generation))
    DecideAgain();
  End("kept as a profile of its own");
#ifdef HAVE_DVBRIDGE
  DVBRIDGE::PictureProfileChanged();
#endif
  return Kept::YES;
}
} // namespace TRIAL

namespace LIST
{
std::vector<Profile> All()
{
  const auto settings = SettingsNow();
  return settings ? Saved(*settings, nullptr) : std::vector<Profile>();
}

bool Replace(const std::vector<Profile>& profiles)
{
  const auto settings = SettingsNow();
  const std::string text = Serialize(profiles);
  const auto back = Parse(text);
  // (read back before it is kept, as the editor does; and a text that is not read now is not lost for this)
  std::string why;
  return settings && back && *back == profiles && profiles.size() <= MAX_PROFILES && text.size() <= MAX_TEXT &&
         (Saved(*settings, &why), why.empty()) &&
         std::ranges::all_of(profiles, [](const Profile& p) { return std::ranges::all_of(p.sets, Valid); }) &&
         settings->SetString(SETTING_TEXT, text);
}

std::string Import(const std::string& bytes)
{
  const auto settings = SettingsNow();
  FILES::Read read = FILES::FromBytes(bytes, false);
  if (settings)
    FILES::CheckValues(read, ValidIn(*settings));
  if (!settings || read.refusal != FILES::Refusal::NONE)
    return RefusalText(read.refusal);
  // (through a file of its own, so that the way back is the one of the editor)
  const std::string file = CSpecialProtocol::TranslatePath("special://temp/hades-picture-profiles-phone.txt");
  unlink(file.c_str());
  if (!FILES::CreateLocal(file, bytes, nullptr, 0600))
    return RefusalText(FILES::Refusal::UNREADABLE);
  const std::string current = settings->GetSetting(SETTING_TEXT) ? settings->GetString(SETTING_TEXT) : std::string();
  const FILES::Result result = FILES::Import(
      file, BackupPath(), current, ValidIn(*settings), [](const std::vector<Profile>&) { return FILES::Answer::YES; },
      [](const std::vector<Profile>& profiles) { return Replace(profiles); },
      [&settings](const std::string& previous)
      { return settings->SetString(SETTING_TEXT, previous) && settings->GetString(SETTING_TEXT) == previous; });
  unlink(file.c_str());
  if (result.outcome != FILES::Outcome::DONE)
    return RefusalText(FILES::Refusal::UNREADABLE);
  CLog::Log(LOGINFO, "Picture profiles: {} came from a phone; those before are kept in {}", result.read.profiles.size(),
            BackupPath());
  return "";
}

std::string FileText()
{
  return FILES::FileText(All());
}

bool Valid(const Set& set)
{
  const auto settings = SettingsNow();
  return settings && ValidFor(*settings, set.setting, set.value);
}

std::string NameOf(Format format)
{
  return FormatName(format);
}

std::string NameOf(const PeakRange& peak)
{
  return PeakName(peak);
}

std::string NameOf(const Display& display)
{
  return DisplayName(display);
}

std::string NameOf(const VideoSpec& video)
{
  std::string text;
  if (video.width || video.height)
    text = (video.width ? std::to_string(video.width) : "*") + "×" + (video.height ? std::to_string(video.height) : "*");
  if (video.milliFps)
    text += (text.empty() ? "" : " · ") + RateText(video.milliFps) + " fps";
  if (video.scan != Scan::UNSPECIFIED)
    text += (text.empty() ? "" : " · ") + ScanName(video.scan);
  if (video.views != Views::UNSPECIFIED)
    text += (text.empty() ? "" : " · ") + ViewsName(video.views);
  return text;
}

std::string SettingName(const std::string& id)
{
  const auto settings = SettingsNow();
  return settings ? PROFILES::SettingName(*settings, id) : id;
}

std::string ValueName(const Set& set)
{
  const auto settings = SettingsNow();
  return settings ? PROFILES::ValueName(*settings, set.setting, set.value) : std::to_string(set.value);
}

std::optional<Facts> PlayingFacts()
{
  std::unique_lock lock(g_lock);
  return g_fileDecided && g_kept[0].decision ? std::optional(g_kept[0].facts) : std::nullopt;
}
} // namespace LIST

bool CProfilesSettings::OnSettingChanging(const std::shared_ptr<const CSetting>& setting)
{
  if (!setting || setting->GetId() != SETTING_TEXT ||
      setting->GetType() != SettingType::String)
    return true;
  std::string why;
  if (Parse(std::static_pointer_cast<const CSettingString>(setting)->GetValue(), &why))
    return true;
  CLog::Log(LOGWARNING, "Picture profiles: a text that is not read was refused ({}); the profiles "
                        "before are kept", why);
  return false;
}

void CProfilesSettings::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (setting && (setting->GetId() == SETTING_ON || setting->GetId() == SETTING_TEXT))
    COMPARE::End("the profiles were changed");
}

void CProfilesSettings::OnSettingAction(const std::shared_ptr<const CSetting>& setting)
{
  if (setting && setting->GetId() == SETTING_EDIT)
    Edit();
  else if (setting && setting->GetId() == SETTING_PEAK_COPY)
    CopyPeak();
}

} // namespace KODI::SETTINGS::PROFILES
