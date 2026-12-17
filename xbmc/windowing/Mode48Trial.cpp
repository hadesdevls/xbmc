/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Mode48Trial.h"

#include "ServiceBroker.h"
#include "application/Application.h"
#include "dialogs/GUIDialogYesNo.h"
#include "filesystem/File.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "jobs/JobManager.h"
#include "messaging/helpers/DialogHelper.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/Digest.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/Mode48.h"
#include "windowing/VideoModeChange.h"
#include "windowing/WinSystem.h"

#include <chrono>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace KODI::WINDOWING::MODE48
{
namespace
{
constexpr const char* ANSWERS_FILE = "special://profile/hades-48hz.txt";
//! The question goes away by itself after this, as a refusal (Kodi's own question of a change of
//! resolution waits as long: CDisplaySettings::OnSettingChanging())
constexpr int ASK_SECONDS = 15;
//! How long the mode may take to reach the output: a change of mode that the window system holds
//! for the commit that sets up the output of the video goes out with its first picture, and one that
//! the driver refuses is tried again for a few seconds (CModesetRetry) before it is given up
constexpr std::chrono::milliseconds OUTCOME_WAIT{30000};
constexpr std::chrono::milliseconds OUTCOME_LOOK{50};

//! The question of a display, size and kind, from the choice that asks it to its answer
struct Asked
{
  std::string key;
  //! its job is under way (the mode was set): another change to the same mode joins it
  bool followed{false};
};

struct State
{
  std::mutex lock;
  //! the display in use: the SHA-256 of its EDID; empty: not known
  std::string display;
  CAnswers answers;
  bool read{false};
  std::optional<Asked> asked;
  //! the key of each resolution made, by its place
  std::map<int, std::string> keyOf;
  //! the answers were forgotten this many times (an answer given before that counts no more)
  unsigned int forgets{0};
  //! what the log said last of a choice (each re-choice during a video would say it again)
  std::string told;
};

State& TheState()
{
  static State state;
  return state;
}

// (under the lock of the state: the answers are read once, before the first one is needed)
void ReadAnswers(State& s)
{
  if (s.read)
    return;
  s.read = true;
  XFILE::CFile file;
  std::vector<uint8_t> data;
  if (XFILE::CFile::Exists(ANSWERS_FILE, false) && file.LoadFile(ANSWERS_FILE, data) >= 0 &&
      data.size() < 64 * 1024)
    s.answers.Parse(std::string(data.begin(), data.end()));
}

// (under the lock of the state, so that two answers are written in the order they were given)
void WriteAnswers(const CAnswers& answers)
{
  if (answers.Empty())
  {
    if (XFILE::CFile::Exists(ANSWERS_FILE, false) && !XFILE::CFile::Delete(ANSWERS_FILE))
      CLog::Log(LOGWARNING, "48 Hz: the answers of the displays could not be deleted ({})",
                ANSWERS_FILE);
    return;
  }
  const std::string text = answers.Text();
  const std::string temporary = std::string(ANSWERS_FILE) + ".new";
  XFILE::CFile file;
  if (!file.OpenForWrite(temporary, true) ||
      file.Write(text.data(), text.size()) != static_cast<ssize_t>(text.size()))
  {
    CLog::Log(LOGWARNING, "48 Hz: the answers of the displays could not be written ({})",
              ANSWERS_FILE);
    return;
  }
  file.Close();
  if (!XFILE::CFile::Rename(temporary, ANSWERS_FILE))
    CLog::Log(LOGWARNING, "48 Hz: the answers of the displays could not be written ({})",
              ANSWERS_FILE);
}

//! The answer for key, where the answers were not forgotten since forgets; false: they were
bool Record(const std::string& key, Answer answer, unsigned int forgets)
{
  State& s = TheState();
  std::unique_lock lock(s.lock);
  if (s.asked && s.asked->key == key)
    s.asked.reset();
  if (s.forgets != forgets)
    return false;
  ReadAnswers(s);
  if (s.answers.Set(key, answer))
    WriteAnswers(s.answers);
  return true;
}

//! The question of key is over without an answer (it is asked again the next time, and the log
//! says so again)
void NotAsked(const std::string& key)
{
  State& s = TheState();
  std::unique_lock lock(s.lock);
  if (s.asked && s.asked->key == key)
  {
    s.asked.reset();
    s.told.clear();
  }
}

//! The display is in a mode made for key now
bool InModeOf(const std::string& key)
{
  CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem)
    return false;
  const RESOLUTION current = winSystem->GetGfxContext().GetVideoResolution();
  State& s = TheState();
  std::unique_lock lock(s.lock);
  const auto it = s.keyOf.find(static_cast<int>(current));
  return it != s.keyOf.end() && it->second == key;
}

//! Kodi's own choice again, where the display is in a mode made for key (or in any mode made here,
//! with an empty key)
void GoBack(const std::string& key)
{
  CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem)
    return;
  auto& gfx = winSystem->GetGfxContext();
  const RESOLUTION current = gfx.GetVideoResolution();
  if (!CDisplaySettings::IsDoubled(current) || (!key.empty() && !InModeOf(key)))
    return;
  const RESOLUTION fallback = CDisplaySettings::GetInstance().DoubledFallback(current);
  CLog::Log(LOGINFO, "48 Hz: back to Kodi's own choice, {}",
            gfx.GetResInfo(fallback).strMode);
  // (the player's change of mode, as the one it goes back from: CSettingsWindowResize)
  const CVideoModeChange::CScope playerSetsMode;
  gfx.SetVideoResolution(fallback, false);
}

/*!
 * \brief The job of a change to a mode made for key: the mode is followed to the output, and the
 *        question asked where it is due
 * \param ask the display has no answer for key (else it kept the mode before)
 * \param forgets State::forgets when the change was made
 */
void Follow(const std::string& key, bool ask, unsigned int forgets)
{
  CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem)
    return;

  // The mode on the output, or refused by the driver. (What the window system says is of the mode
  // selected last; the display is still in the mode of key after it is read, so it is of that mode:
  // a change to another one makes it the resolution of the display before it selects that mode.)
  int outcome = OUTCOME_PENDING;
  const auto until = std::chrono::steady_clock::now() + OUTCOME_WAIT;
  while (true)
  {
    outcome = winSystem->DoubledModeOutcome();
    if (!InModeOf(key))
    {
      // (the video ended, or got another mode, before it was seen)
      if (ask)
        NotAsked(key);
      return;
    }
    if (outcome != OUTCOME_PENDING || std::chrono::steady_clock::now() >= until)
      break;
    if (g_application.IsStopping())
      return;
    std::this_thread::sleep_for(OUTCOME_LOOK);
  }

  if (outcome != OUTCOME_SHOWN)
  {
    const bool refused = outcome == OUTCOME_REFUSED;
    CLog::Log(LOGWARNING,
              "48 Hz: {}: Kodi's own choice comes back, and the mode is not tried again on this "
              "display at this size ({}) until the setting is turned off and on",
              refused ? std::string("the driver refused the mode")
                      : StringUtils::Format("the mode did not reach the output in {} s",
                                            OUTCOME_WAIT.count() / 1000),
              key);
    Record(key, Answer::REFUSED, forgets);
    GoBack(key);
    return;
  }
  if (!ask)
  {
    CLog::Log(LOGINFO, "48 Hz: the mode is on the output; the display kept it before ({})", key);
    return;
  }

  // The question. (Not while another one is open: the yes/no dialog is one window.)
  CGUIComponent* gui = CServiceBroker::GetGUI();
  CGUIDialogYesNo* dialog =
      gui ? gui->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO) : nullptr;
  if (!dialog || dialog->IsDialogRunning())
  {
    CLog::Log(LOGINFO,
              "48 Hz: another question is open: Kodi's own choice comes back, and the display is "
              "asked the next time ({})",
              key);
    NotAsked(key);
    GoBack(key);
    return;
  }
  std::string text = CGUIUtils::GetHadesString(63205, 57825);
  StringUtils::Replace(text, "{0}", std::to_string(ASK_SECONDS));
  CLog::Log(LOGINFO, "48 Hz: the mode is on the output; the user is asked whether to keep it ({} s, {})",
            ASK_SECONDS, key);
  // (the default button is "Go back": a dialog that something else closes, Back, or the end of the
  // time answer no; only "Keep 48 Hz" keeps it)
  const MESSAGING::HELPERS::DialogResponse answer = MESSAGING::HELPERS::ShowYesNoDialogText(
      CVariant{CGUIUtils::GetHadesString(63204, 57824)}, CVariant{text},
      CVariant{CGUIUtils::GetHadesString(63206, 57826)},
      CVariant{CGUIUtils::GetHadesString(63207, 57827)}, ASK_SECONDS * 1000);
  if (g_application.IsStopping())
    return;
  const bool yes = answer == MESSAGING::HELPERS::DialogResponse::CHOICE_YES;
  const bool kept = Record(key, yes ? Answer::KEPT : Answer::REFUSED, forgets);
  if (!kept)
  {
    CLog::Log(LOGINFO, "48 Hz: the setting was turned off meanwhile: the answer is not kept");
    GoBack(key);
    return;
  }
  if (yes)
  {
    CLog::Log(LOGINFO, "48 Hz: kept: the display takes the mode at this size ({})", key);
    return;
  }
  CLog::Log(LOGINFO,
            "48 Hz: not kept ({}): Kodi's own choice comes back, and the mode is not tried again on "
            "this display at this size ({}) until the setting is turned off and on",
            answer == MESSAGING::HELPERS::DialogResponse::CHOICE_NO
                ? "\"Go back\", Back, or the time ran out"
                : "the dialog was closed by something else",
            key);
  GoBack(key);
}
} // namespace

void CMode48::SetDisplay(const std::vector<uint8_t>& edid)
{
  std::string display;
  if (!edid.empty())
    display = UTILITY::CDigest::Calculate(UTILITY::CDigest::Type::SHA256, edid.data(), edid.size());
  State& s = TheState();
  std::unique_lock lock(s.lock);
  s.display = std::move(display);
}

RESOLUTION CMode48::Choose(RESOLUTION res,
                           const std::function<RESOLUTION()>& sized,
                           float fps,
                           bool is3D,
                           bool nativeDV,
                           bool hdr,
                           bool byOverride,
                           bool wholeMultipleKept)
{
  const auto settingsComponent = CServiceBroker::GetSettingsComponent();
  const auto settings = settingsComponent ? settingsComponent->GetSettings() : nullptr;
  Query q;
  q.setting = settings && settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESTRY48HZ);
  if (!q.setting)
    return res;
  q.fps = fps;
  q.is3D = is3D;
  q.byOverride = byOverride;
  q.wholeMultipleKept = wholeMultipleKept;

  // What the display has, read only for a video of 47.952 or 48 fps (Decide() says no to any other
  // first)
  CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
  const CDisplaySettings& display = CDisplaySettings::GetInstance();
  RESOLUTION_INFO chosen;
  RESOLUTION_INFO made;
  const RESOLUTION sizedRes = (Is48(fps) || Is47952(fps)) && winSystem && res >= RES_DESKTOP &&
                                       !CDisplaySettings::IsDoubled(res) && sized
                                   ? sized()
                                   : RES_INVALID;
  if (sizedRes >= RES_DESKTOP && !CDisplaySettings::IsDoubled(sizedRes))
  {
    chosen = display.GetResolutionInfo(sizedRes);
    // (a mode of the display's list: GBM names its place among the connector's modes in strId)
    q.progressive2D = !chosen.strId.empty() && (chosen.dwFlags & D3DPRESENTFLAG_MODEMASK) == 0;
    q.refresh = chosen.fRefreshRate;

    // A mode that the display announces at the video's rate at that size: Kodi's to choose, or the
    // user's to leave out of the whitelist
    std::vector<RESOLUTION> all;
    winSystem->GetGfxContext().GetAllowedResolutions(all);
    const auto sameSize = [&chosen](const RESOLUTION_INFO& info)
    {
      return info.iScreenWidth == chosen.iScreenWidth &&
             info.iScreenHeight == chosen.iScreenHeight &&
             (info.dwFlags & D3DPRESENTFLAG_MODEMASK) == 0;
    };
    for (const RESOLUTION r : all)
    {
      const RESOLUTION_INFO& info = display.GetResolutionInfo(r);
      if (r >= RES_DESKTOP && sameSize(info) && std::fabs(info.fRefreshRate - fps) < 0.01f)
        q.announced = true;
    }

    // The 24 Hz mode at that size that the 48 Hz mode is made of: the first of them that makes one
    // (a display may list a 24 Hz mode of other totals too), of the whitelist, where the user has one
    // (a user who leaves out every 24 Hz mode of a size wants no film rate there)
    const std::vector<CVariant> whitelist =
        settings->GetList(CSettings::SETTING_VIDEOSCREEN_WHITELIST);
    std::vector<RESOLUTION> candidates;
    if (whitelist.empty())
      candidates = all;
    else
      for (const auto& mode : whitelist)
        candidates.push_back(display.GetResFromString(mode.asString()));
    for (const RESOLUTION r : candidates)
    {
      const RESOLUTION_INFO& info = display.GetResolutionInfo(r);
      if (r >= RES_DESKTOP && sameSize(info) && std::fabs(info.fRefreshRate - 24.0f) < 0.001f &&
          winSystem->DoubledMode(r, !Is48(fps), made))
      {
        q.base = true;
        break;
      }
    }
  }

  State& s = TheState();
  std::unique_lock lock(s.lock);
  ReadAnswers(s);
  q.known = !s.display.empty();
  const std::string key =
      q.known && q.base ? KeyOf(s.display, made.iScreenWidth, made.iScreenHeight, hdr) : "";
  q.answer = key.empty() ? Answer::NONE : s.answers.Of(key);
  // (a question whose mode was never set gives way: the video it was for did not get it)
  q.otherAsked = s.asked && s.asked->followed && s.asked->key != key;
  const Decision decision = Decide(q);

  RESOLUTION result = res;
  if (decision.verdict != Verdict::NO)
  {
    // (one of each question, so that a change to it has the display asked; a choice made in it goes
    // on from the one it was made for: sized, which is res but for native Dolby Vision; where the
    // display is in it already, it stays in it)
    const RESOLUTION doubled = CDisplaySettings::GetInstance().AddDoubled(
        made, key, res, sizedRes, winSystem->GetGfxContext().GetVideoResolution());
    if (doubled == RES_INVALID)
    {
      CLog::Log(LOGWARNING, "48 Hz: no more modes can be made while Kodi runs: Kodi's choice {} stays",
                display.GetResolutionInfo(res).strMode);
      return res;
    }
    s.keyOf[static_cast<int>(doubled)] = key;
    if (decision.verdict == Verdict::ASK && !(s.asked && s.asked->key == key))
      s.asked = Asked{key, false};
    result = doubled;
  }

  // The log, for a video of 47.952 or 48 fps, once for each choice
  if (Is48(fps) || Is47952(fps))
  {
    const std::string kodis = display.GetResolutionInfo(res).strMode;
    std::string told;
    if (decision.verdict == Verdict::NO)
      told = StringUtils::Format("48 Hz (\"Try 48 Hz on this display\"): Kodi's choice{} stays: {}",
                                 kodis.empty() ? "" : " " + kodis, decision.why);
    else
      told = StringUtils::Format(
          "48 Hz (\"Try 48 Hz on this display\"): {}, made of the display's 24 Hz mode, instead of "
          "Kodi's choice {}: {}{}",
          made.strMode, kodis, decision.why,
          nativeDV ? "; native Dolby Vision goes in no 48 Hz mode: the video goes without it, in the "
                     "mode that it gets without it, as in a 48 Hz mode that the display announces"
                   : "");
    if (told != s.told)
    {
      s.told = told;
      CLog::Log(LOGINFO, "{}", told);
    }
  }
  return result;
}

void CMode48::Changed(RESOLUTION res, bool made)
{
  State& s = TheState();
  std::unique_lock lock(s.lock);
  const auto it = s.keyOf.find(static_cast<int>(res));
  if (it == s.keyOf.end())
    return;
  const std::string key = it->second;
  const bool ask = s.asked && s.asked->key == key;
  if (!made)
  {
    CLog::Log(LOGWARNING,
              "48 Hz: the change to the mode was not made: Kodi's own choice comes next, and the "
              "mode is not tried again on this display at this size ({}) until the setting is "
              "turned off and on",
              key);
    if (ask)
      s.asked.reset();
    ReadAnswers(s);
    if (s.answers.Set(key, Answer::REFUSED))
      WriteAnswers(s.answers);
    return;
  }
  if (ask)
  {
    // (another change to the same mode, while its question is under way, joins it)
    if (s.asked->followed)
      return;
    s.asked->followed = true;
  }
  const unsigned int forgets = s.forgets;
  lock.unlock();
  CServiceBroker::GetJobManager()->Submit([key, ask, forgets]() { Follow(key, ask, forgets); });
}

void CMode48::Forget()
{
  {
    State& s = TheState();
    std::unique_lock lock(s.lock);
    s.answers.Forget();
    s.read = true;
    ++s.forgets;
    s.asked.reset();
    s.told.clear();
    WriteAnswers(s.answers);
  }
  CLog::Log(LOGINFO, "48 Hz: \"Try 48 Hz on this display\" is off: every display's answer is "
                     "forgotten");
  // (a video in such a mode goes back to Kodi's own choice now)
  GoBack("");
}

} // namespace KODI::WINDOWING::MODE48
