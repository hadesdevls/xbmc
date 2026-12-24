/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogHadesCompare.h"

#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogSelect.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/HadesProfileCompare.h"
#include "settings/HadesProfilesKodi.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

using namespace std::chrono_literals;
namespace PROFILES = KODI::SETTINGS::PROFILES;
namespace COMPARE = KODI::SETTINGS::PROFILES::COMPARE;

namespace
{
//! How long the video may take to play again where the comparison was started with it paused
constexpr auto RESUME = 3s;

std::string Text(uint32_t id)
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
}

std::shared_ptr<CApplicationPlayer> Player()
{
  return CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
}

CGUIWindowManager& Windows()
{
  return CServiceBroker::GetGUI()->GetWindowManager();
}

//! The names as the lists of the video settings say them: numbered where two profiles have the same
std::vector<std::string> NamesOf(const std::vector<PROFILES::Chosen>& choices)
{
  const bool number =
      std::ranges::any_of(choices, [](const auto& choice) { return !choice.variant.empty(); });
  std::vector<std::string> names;
  for (const auto& choice : choices)
  {
    const std::string name = choice.none ? CGUIUtils::GetHadesString(60802, 60802) : choice.name;
    names.push_back(number && !choice.none ? std::to_string(names.size() + 1) + ". " + name : name);
  }
  return names;
}

//! A list over the video, open at a row, which has a mark if it is what the video has now
//! \return the row chosen, or nothing where it was closed
std::optional<int> Choose(const std::string& heading,
                          const std::vector<std::string>& rows,
                          int first,
                          bool inUse)
{
  auto* dialog = Windows().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
  if (!dialog)
    return std::nullopt;
  dialog->Reset();
  dialog->SetHeading(CVariant{heading});
  for (const std::string& row : rows)
    dialog->Add(row);
  if (inUse)
    dialog->SetSelected(first);
  else
    dialog->SetFocusedRow(first);
  dialog->Open();
  // (closed by something else, it answers with the row selected at the start)
  if (!dialog->IsConfirmed() || dialog->GetSelectedItem() < 0)
    return std::nullopt;
  return dialog->GetSelectedItem();
}
} // namespace

std::string CGUIDialogHadesCompare::m_names[2];
bool CGUIDialogHadesCompare::m_on = false;
bool CGUIDialogHadesCompare::m_asking = false;
bool CGUIDialogHadesCompare::m_quiet = false;
bool CGUIDialogHadesCompare::m_live = false;
unsigned int CGUIDialogHadesCompare::m_video = 0;
std::chrono::steady_clock::time_point CGUIDialogHadesCompare::m_began;

CGUIDialogHadesCompare::CGUIDialogHadesCompare()
  : CGUIDialogHadesOverlay(WINDOW_DIALOG_HADES_COMPARE,
                           "DialogHadesCompare.xml",
                           "special://xbmc/system/hades/overlays/DialogHadesCompare.xml")
{
}

bool CGUIDialogHadesCompare::Offered()
{
  size_t now = 0;
  uint64_t generation = 0;
  return Windows().GetActiveWindow() == WINDOW_FULLSCREEN_VIDEO && !COMPARE::Active() &&
         COMPARE::Choices(now, generation).size() >= 2;
}

bool CGUIDialogHadesCompare::Ask()
{
  size_t now = 0;
  uint64_t generation = 0;
  const std::vector<PROFILES::Chosen> choices = COMPARE::Choices(now, generation);
  if (choices.size() < 2)
    return false;
  const std::vector<std::string> names = NamesOf(choices);
  // the profile of the video is the first of the two offered, and the next one in the list the second
  size_t a = now;
  size_t b = now ? 0 : 1;
  if (choices.size() > 2)
  {
    const auto first = Choose(Text(65931), names, static_cast<int>(a), true);
    if (!first)
      return false;
    a = static_cast<size_t>(*first);
    std::vector<size_t> others;
    std::vector<std::string> rows;
    int selected = 0;
    for (size_t i = 0; i < choices.size(); ++i)
      if (i != a)
      {
        // (what the video has now is what the other one is compared with)
        if (i == now)
          selected = static_cast<int>(others.size());
        others.push_back(i);
        rows.push_back(names[i]);
      }
    const auto second = Choose(Text(65932), rows, selected, a != now);
    if (!second)
      return false;
    b = others[static_cast<size_t>(*second)];
  }
  switch (COMPARE::Begin(choices[a], choices[b], generation, DVBRIDGE::PictureProfileRoute()))
  {
    case COMPARE::Begun::NO:
      return false;
    case COMPARE::Begun::SAME:
      KODI::MESSAGING::HELPERS::ShowOKDialogText(CVariant{Text(65930)}, CVariant{Text(65937)});
      return false;
    case COMPARE::Begun::YES:
      break;
  }
  m_names[0] = names[a];
  m_names[1] = names[b];
  m_on = true;
  m_quiet = false;
  m_live = false;
  m_video = DVBRIDGE::VideoNumber();
  m_began = std::chrono::steady_clock::now();
  // (two pictures in movement: a video that was paused for the menu plays again)
  if (const auto player = Player(); player && player->IsPausedPlayback())
    player->Pause();
  return true;
}

bool CGUIDialogHadesCompare::OnPlayerAction(const CAction& action)
{
  if (!COMPARE::Active() || Windows().GetActiveWindow() != WINDOW_FULLSCREEN_VIDEO ||
      Windows().HasModalDialog(true))
    return false;
  switch (action.GetID())
  {
    case ACTION_SELECT_ITEM:
    case ACTION_SHOW_OSD:
    case ACTION_MOUSE_LEFT_CLICK:
    case ACTION_TOUCH_TAP:
      COMPARE::Switch();
      return true;
    case ACTION_NAV_BACK:
    case ACTION_PREVIOUS_MENU:
    case ACTION_SHOW_GUI:
    case ACTION_MOUSE_RIGHT_CLICK:
      Finish();
      return true;
    default:
      return false;
  }
}

void CGUIDialogHadesCompare::Finish()
{
  enum class Answer
  {
    AS_IT_WAS,
    FIRST,
    SECOND,
    GO_ON
  };
  // (one of the two is often what the video had: it has no row of its own)
  std::vector<std::pair<Answer, std::string>> answers{{Answer::AS_IT_WAS, Text(65934)}};
  for (const bool second : {false, true})
    if (!COMPARE::WasBefore(second))
      answers.emplace_back(second ? Answer::SECOND : Answer::FIRST,
                           StringUtils::Format(Text(65935), m_names[second]));
  answers.emplace_back(Answer::GO_ON, Text(65936));
  std::vector<std::string> rows;
  for (const auto& answer : answers)
    rows.push_back(answer.second);

  m_asking = true;
  const auto row = Choose(Text(65930), rows, 0, false);
  m_asking = false;
  // (it ended while the question was there: the video was paused, or another one plays)
  if (!COMPARE::Active())
    return;
  const Answer answer = row && static_cast<size_t>(*row) < answers.size()
                            ? answers[static_cast<size_t>(*row)].first
                            : Answer::AS_IT_WAS;
  if (answer == Answer::GO_ON)
    return;
  m_quiet = true;
  if (answer == Answer::AS_IT_WAS)
    COMPARE::End("left as it was");
  else if (COMPARE::Keep(answer == Answer::SECOND))
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info,
                                          CGUIUtils::GetHadesString(60800, 60800),
                                          m_names[answer == Answer::SECOND]);
  else
    m_quiet = false;
}

void CGUIDialogHadesCompare::UpdateVisibility()
{
  if (!m_on)
    return;
  const auto player = Player();
  const bool playing = player && player->IsPlayingVideo() && DVBRIDGE::VideoNumber() == m_video;
  const bool live = playing && !player->IsPausedPlayback() &&
                    Windows().GetActiveWindow() == WINDOW_FULLSCREEN_VIDEO;
  m_live = m_live || live;
  if (!live && (m_live || !playing || std::chrono::steady_clock::now() - m_began > RESUME))
    COMPARE::End("the video was paused, stopped or left");
  if (!COMPARE::Active())
  {
    m_on = false;
    if (m_asking)
      if (auto* dialog = Windows().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT))
        dialog->Close();
    if (IsDialogRunning())
      Close();
    if (!m_quiet && playing)
      CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, Text(65930), Text(65938));
    return;
  }
  const bool second = COMPARE::Second();
  SetProperty("hades.compare.a", m_names[0]);
  SetProperty("hades.compare.b", m_names[1]);
  SetProperty("hades.compare.on", second ? "b" : "a");
  // (nothing over the video hides which one is on, but for what is in the same corner)
  constexpr int OVER[] = {WINDOW_DIALOG_VIDEO_OSD, WINDOW_DIALOG_FULLSCREEN_INFO,
                          WINDOW_DIALOG_PLAYER_PROCESS_INFO, WINDOW_DIALOG_HADES_SCOPES,
                          WINDOW_DIALOG_HADES_PLAYER_INFO};
  if (std::ranges::any_of(OVER, [](int id) { return Windows().IsWindowActive(id); }))
  {
    if (IsDialogRunning())
      Close();
  }
  else
    Open();
}
