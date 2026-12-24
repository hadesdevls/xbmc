/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "StereoLines.h"

#include "ServiceBroker.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "dialogs/GUIDialogYesNo.h"
#include "drm/DRMStereo.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/StereoOutputChoice.h"
#include "guilib/WindowIDs.h"
#include "jobs/JobManager.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/helpers/DialogHelper.h"
#include "network/ProjectorControl.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <atomic>
#include <chrono>
#include <thread>

using namespace std::chrono_literals;

namespace KODI::WINDOWING::GBM::STEREO_LINES
{
namespace
{
//! being asked, or asked since Kodi started and not answered: not again until it starts again
std::atomic<bool> g_asked{false};

//! The film is still there, in 3D (the question is about it)
bool StillThere()
{
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const CWinSystemBase* window = CServiceBroker::GetWinSystem();
  return !g_application.IsStopping() && player && player->IsPlayingVideo() && window &&
         KODI::GUILIB::STEREO_OUTPUT::TwoEyes(window->GetGfxContext().GetStereoMode());
}

void Ask(const Lines& lines, uint64_t display)
{
  // (the display goes dark for a moment as it takes the mode: nobody would see the question. And a projector is asked
  // meanwhile whether it can be switched from here)
  const auto start = std::chrono::steady_clock::now();
  auto can = PROJECTOR::CanSwitchToStereo();
  for (auto waited = 0ms; waited < 4s || (can == PROJECTOR::CanStereo::UNKNOWN && waited < 10s);
       waited = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start))
  {
    if (!StillThere())
    {
      g_asked = false;
      return;
    }
    std::this_thread::sleep_for(200ms);
    can = PROJECTOR::CanSwitchToStereo();
  }
  // (the question is one window: another one that is open comes first, and this one with the next film)
  CGUIComponent* gui = CServiceBroker::GetGUI();
  CGUIDialogYesNo* dialog = gui ? gui->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO) : nullptr;
  if (!dialog || dialog->IsDialogRunning() || !StillThere())
  {
    g_asked = false;
    return;
  }
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const auto fill = [&strings](uint32_t id, std::initializer_list<std::string> values)
  {
    std::string text = strings.Get(id);
    int i = 0;
    for (const std::string& value : values)
      StringUtils::Replace(text, "{" + std::to_string(i++) + "}", value);
    return text;
  };
  const std::string now = std::to_string(lines.height) + "p";
  const std::string full = std::to_string(lines.fullHeight) + "p";
  const bool byHades = can == PROJECTOR::CanStereo::YES;
  const std::string text = fill(66992, {now, EyeText(lines.sideBySide, lines.width, lines.height), full,
                                        EyeText(lines.sideBySide, lines.fullWidth, lines.fullHeight),
                                        strings.Get(byHades ? 66994 : 66993)});
  CLog::Log(LOGINFO, "3D output: the user is asked whether to keep {} ({} s; the display is then switched to 3D {})", full,
            ASK_SECONDS, byHades ? "over the network" : "by hand");
  const auto response = MESSAGING::HELPERS::ShowYesNoDialogText(
      CVariant{strings.Get(59979)}, CVariant{text}, CVariant{fill(66996, {now})}, CVariant{fill(66995, {full})},
      ASK_SECONDS * 1000);
  if (g_application.IsStopping())
    return;
  const Answer answer = response == MESSAGING::HELPERS::DialogResponse::CHOICE_YES ? Answer::KEEP
                        : response == MESSAGING::HELPERS::DialogResponse::CHOICE_NO && !dialog->IsAutoClosed()
                            ? Answer::STAY
                            : Answer::NOTHING;
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const std::string kept = settings->GetString(CSettings::SETTING_VIDEOSCREEN_HADES3DLINES);
  const Answered answered = What(answer, kept, display);
  CLog::Log(LOGINFO, "3D output: {}",
            answer == Answer::KEEP   ? "\"Automatic, keep 2160p\" from now on, as the user chose"
            : answer == Answer::STAY ? "it stays as it is on this display, as the user chose: not asked again"
                                     : "no answer: it stays as it is, and is asked again once Kodi starts again");
  if (answered.kept != kept)
    settings->SetString(CSettings::SETTING_VIDEOSCREEN_HADES3DLINES, answered.kept);
  if (answered.setting)
    settings->SetInt(CSettings::SETTING_VIDEOSCREEN_HADES3DOUTPUT, STEREO::OUTPUT_AUTOMATIC_KEEP_LINES);
  if (answer != Answer::NOTHING)
  {
    settings->Save();
    // (what was answered is kept: another display is asked about on its own)
    g_asked = false;
  }
  // (the resolution is set once more, for what is chosen now: CWinSystemGbm::RefuseStereoOutput())
  if (answered.setting && StillThere())
    CServiceBroker::GetAppMessenger()->PostMsg(
        TMSG_SETVIDEORESOLUTION,
        static_cast<int>(CServiceBroker::GetWinSystem()->GetGfxContext().GetVideoResolution()), 1);
}
} // namespace

void GoesOut(const Lines& lines, uint64_t display)
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings || !display || Stays(settings->GetString(CSettings::SETTING_VIDEOSCREEN_HADES3DLINES), display) ||
      g_asked.exchange(true))
    return;
  CServiceBroker::GetJobManager()->Submit([lines, display] { Ask(lines, display); });
}

} // namespace KODI::WINDOWING::GBM::STEREO_LINES
