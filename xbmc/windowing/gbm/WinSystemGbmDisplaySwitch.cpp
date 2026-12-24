/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

// Hades: the picture goes to the next display with one press (DisplaySwitch.h, which says when each
// step is due; here is what each of them does)

#include "WinSystemGbm.h"

#include "ServiceBroker.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPowerHandling.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogYesNo.h"
#include "drm/DRMAtomic.h"
#include "drm/DRMDisplayWatch.h"
#include "drm/DRMOutputChoice.h"
#include "filesystem/File.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/DisplaySettings.h"
#include "utils/SmallFile.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <memory>
#include <mutex>

using namespace KODI::WINDOWING::GBM;

namespace
{
//! The displays that somebody said show Kodi (DISPLAY_MODES::Key()): nothing is asked on them
constexpr const char* DISPLAYS_SEEN_FILE = "special://profile/hades-displays-seen.txt";

int64_t NowMs()
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::shared_ptr<CApplicationPlayer> Player()
{
  return CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
}

/*!
 * \brief Whether a display is connected to an output, as the kernel knows it now: it is read of the
 *        status file of the connector, which the kernel answers without a lock and without asking the
 *        display (status_show() of drm_sysfs.c), so that a film that plays never waits for it
 * \param known what Kodi read last, where there is no such file
 */
bool ConnectedNow(const std::string& node, const std::string& output, bool known)
{
  const std::string card = node.substr(node.find_last_of('/') + 1);
  std::ifstream file("/sys/class/drm/" + card + "-" + output + "/status");
  std::string status;
  if (!(file >> status))
    return known;
  return status == "connected";
}

//! The name that its display gives itself; with the output where that tells no display from another
std::string NameOf(const std::vector<DRMOutput>& outputs, int at)
{
  const DRMOutput& output = outputs[at];
  const auto same = std::ranges::count_if(
      outputs, [&output](const DRMOutput& o) { return o.connected && o.model == output.model; });
  return !output.model.empty() && same < 2 ? output.model : OutputLabel(output, false);
}

std::string Text(uint32_t id, const std::string& first = {}, const std::string& second = {})
{
  std::string text = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
  StringUtils::Replace(text, "{0}", first);
  StringUtils::Replace(text, "{1}", second);
  return text;
}

void Tell(const std::string& text)
{
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, Text(66482), text, 8000);
}
} // namespace

std::vector<DRMOutput> CWinSystemGbm::SwitchOutputs(int& inUse)
{
  // (not asked of the kernel while a film plays, which may be busy with a display: the names are
  // those that Kodi read last then, and what is connected is read below)
  const auto player = Player();
  std::vector<DRMOutput> outputs =
      m_DRM->OwnOutputs(!(player && player->IsPlayingVideo()), false);
  inUse = -1;
  for (size_t i = 0; i < outputs.size(); ++i)
  {
    if (m_DRM->GetOwnConnector(static_cast<int>(i)) == m_DRM->GetConnector())
      inUse = static_cast<int>(i);
    outputs[i].connected =
        ConnectedNow(m_DRM->GetNode(), outputs[i].name, outputs[i].connected);
  }
  return outputs;
}

int CWinSystemGbm::NextDisplay(std::vector<DRMOutput>& outputs, int& inUse)
{
  inUse = -1;
  if (!std::dynamic_pointer_cast<CDRMAtomic>(m_DRM) || !m_DRM->GetConnector())
    return -1;
  outputs = SwitchOutputs(inUse);
  std::vector<DISPLAY_SWITCH::Output> all;
  for (const DRMOutput& output : outputs)
    all.push_back({output.connected, output.nonDesktop});
  return DISPLAY_SWITCH::NextOutput(all, inUse);
}

std::string CWinSystemGbm::SwitchDisplayLabel()
{
  const auto messenger = CServiceBroker::GetAppMessenger();
  const auto now = std::chrono::steady_clock::now();
  std::unique_lock lock(m_switchLabelLock);
  // (asked for each frame that the power menu is shown: looked at once a second, by the thread that
  // draws)
  if (!messenger || !messenger->IsProcessThread() || now < m_switchLabelNext)
    return m_switchLabel;
  m_switchLabelNext = now + std::chrono::seconds(1);
  std::vector<DRMOutput> outputs;
  int inUse = -1;
  const int next = NextDisplay(outputs, inUse);
  m_switchLabel = next < 0 ? std::string() : Text(66481, NameOf(outputs, next));
  return m_switchLabel;
}

void CWinSystemGbm::SwitchDisplay()
{
  const auto messenger = CServiceBroker::GetAppMessenger();
  if (!messenger || !messenger->IsProcessThread() || g_application.IsStopping())
    return;

  if (m_displaySwitch.Active())
  {
    DoDisplaySwitch(m_displaySwitch.Again());
    return;
  }

  // The interface is there, awake, and no question of it is open (another one would be written over
  // it; the one to keep a monitor is among them)
  auto* gui = CServiceBroker::GetGUI();
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const auto* question = gui ? gui->GetWindowManager().GetWindow<CGUIDialogYesNo>(
                                   WINDOW_DIALOG_YES_NO)
                             : nullptr;
  if (!drm || !drm->IsActive() || !gui || !gui->GetSkinInfo() || !question ||
      question->IsDialogRunning() || GetGfxContext().IsCalibrating())
  {
    CLog::Log(LOGINFO, "Display switch: not now (no atomic modesetting, a display that sleeps, a "
                       "question that is open, or the calibration of the picture)");
    return;
  }

  std::vector<DRMOutput> outputs;
  int inUse = -1;
  const int next = NextDisplay(outputs, inUse);
  if (next < 0)
  {
    CLog::Log(LOGINFO, "Display switch: no other output of the graphics card has a display");
    Tell(Text(66484));
    return;
  }
  // (what is drawn for each eye is made for the display in use, and its 3D is of its HDMI link)
  if (GetGfxContext().GetStereoMode() != RenderStereoMode::OFF)
  {
    CLog::Log(LOGINFO, "Display switch: not in 3D");
    Tell(Text(66488));
    return;
  }
  const auto player = Player();
  const bool video = player && player->IsPlayingVideo();
  if (video && !player->LeaveDisplay())
  {
    CLog::Log(LOGINFO, "Display switch: what plays cannot leave its display");
    Tell(Text(66487));
    return;
  }

  m_switchFrom = m_DRM->GetConnector();
  m_switchTo = m_DRM->GetOwnConnector(next);
  m_switchFromName = NameOf(outputs, inUse);
  m_switchToName = NameOf(outputs, next);
  m_switchAsked = QualifiedOutputName(outputs[next]);
  m_switchAskedBefore = m_monitorSetting;
  m_switchUnanswered = false;
  // (the display that Kodi is on is one that shows it)
  DisplaySeen(true);
  CLog::Log(LOGINFO, "Display switch: from {} ({}) to {} ({}){}", m_switchFrom->GetName(),
            m_switchFromName, m_switchTo->GetName(), m_switchToName,
            video ? ", with the video that plays" : "");
  m_displaySwitch.Start(NowMs(), video);
}

void CWinSystemGbm::TickDisplaySwitch()
{
  if (!m_displaySwitch.Active() || m_displaySwitchQueued)
    return;
  const auto messenger = CServiceBroker::GetAppMessenger();
  if (!messenger)
    return;

  // Between two frames, as a look at the modes (LookAtModes()): the step may set a mode. The window
  // system is the one of then (none where Kodi has ended it).
  struct Call
  {
    KODI::MESSAGING::ThreadMessageCallback message;
  };
  auto* call = new Call{};
  call->message.userptr = call;
  // (freed if Kodi stops before it is run)
  call->message.discard = [](void* data) { delete static_cast<Call*>(data); };
  call->message.callback = [](void* data)
  {
    std::unique_ptr<Call> owned(static_cast<Call*>(data));
    if (auto* gbm = dynamic_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem()))
      gbm->StepDisplaySwitch();
  };
  m_displaySwitchQueued = true;
  messenger->PostMsg(TMSG_CALLBACK, -1, -1, &call->message);
}

void CWinSystemGbm::StepDisplaySwitch()
{
  m_displaySwitchQueued = false;
  if (!m_displaySwitch.Active() || g_application.IsStopping())
    return;

  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const auto player = Player();
  DISPLAY_SWITCH::Facts facts;
  facts.now = NowMs();
  facts.playing = player && player->IsPlayingVideo();
  facts.closed = facts.playing && m_displaySwitch.WithVideo() && player->HasLeftDisplay();
  if (m_displaySwitch.WaitsForOutput())
  {
    // (the interface itself leaves Dolby Vision, HDR10 and BT.2020 first, and does not come back to
    // them until this is over: DisplaySwitching())
    DVMenusStop("the picture goes to another display");
    facts.outputBusy = OutputMoveBlocked();
  }
  facts.modeChange = drm && drm->ModesetPending();
  facts.displayWait = m_dispReset;
  facts.displayGone = m_displaySwitch.Asks() &&
                      !ConnectedNow(m_DRM->GetNode(), m_switchTo->GetName(), true) &&
                      ConnectedNow(m_DRM->GetNode(), m_switchFrom->GetName(), false);

  const DISPLAY_SWITCH::Do what = m_displaySwitch.Tick(facts);
  if (what == DISPLAY_SWITCH::Do::CLOSE_QUESTION)
  {
    CLog::Log(LOGINFO, "Display switch: nothing is connected to {} any more", m_switchTo->GetName());
    m_switchUnanswered = true;
  }
  DoDisplaySwitch(what);
}

void CWinSystemGbm::DoDisplaySwitch(DISPLAY_SWITCH::Do what)
{
  using DISPLAY_SWITCH::Do;
  switch (what)
  {
    case Do::WAIT:
      return;

    case Do::LEAVE:
    {
      // As when a video stops (CGraphicContext::SetFullScreenVideo()): native Dolby Vision, HDR and
      // the rate of the video end with the mode of the interface
      EndVideoAtOwnRate();
      const RESOLUTION res =
          std::max(CDisplaySettings::GetInstance().GetCurrentResolution(), RES_DESKTOP);
      GetGfxContext().SetVideoResolution(res, false);
      return;
    }

    case Do::MOVE:
    {
      const bool back = m_displaySwitch.GoesBack();
      const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
      OutputMoved how = OutputMoved::STAYED;
      if (drm && drm->IsActive())
        how = MoveOutputTo(back ? m_switchFrom : m_switchTo,
                           back ? "the picture goes back" : "asked with a key or the power menu");
      if (how == OutputMoved::MOVED)
      {
        // For this run of Kodi only, the Monitor setting stays as it is: what follows the displays
        // that are connected later (the one left may drop out for a moment) keeps Kodi here
        m_monitorSetting = back ? m_switchAskedBefore : m_switchAsked;
        m_moveUndo = nullptr;
        if (m_displayWatch)
          m_displayWatch->SetAsked(m_monitorSetting);
        if (back && m_switchUnanswered)
          Tell(Text(66486, m_switchToName, m_switchFromName));
      }
      {
        std::unique_lock lock(m_switchLabelLock);
        m_switchLabelNext = {};
      }
      const auto moved = how == OutputMoved::MOVED    ? DISPLAY_SWITCH::Moved::MOVED
                         : how == OutputMoved::STAYED ? DISPLAY_SWITCH::Moved::STAYED
                                                      : DISPLAY_SWITCH::Moved::LOST;
      DoDisplaySwitch(m_displaySwitch.HasMoved(moved, DisplaySeen(false), NowMs()));
      return;
    }

    case Do::ASK:
      AskDisplaySwitch();
      return;

    case Do::CLOSE_QUESTION:
      if (auto* gui = CServiceBroker::GetGUI())
      {
        auto* question =
            gui->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO);
        if (question && question->IsDialogRunning())
          question->Close(true);
      }
      return;

    case Do::GIVE_UP:
      CLog::Log(LOGWARNING, "Display switch: {} was not taken: the picture stays on {}",
                m_switchTo->GetName(), m_switchFrom->GetName());
      Tell(Text(66485, m_switchToName, m_switchFromName));
      return;

    case Do::RESTART:
      CLog::Log(LOGERROR, "Display switch: Kodi cannot go back to {}: it is started again, which "
                          "takes the display of the settings",
                m_switchFrom->GetName());
      if (const auto messenger = CServiceBroker::GetAppMessenger())
        messenger->PostMsg(TMSG_RESTARTAPP);
      return;

    case Do::OPEN:
    case Do::DONE:
      // (nothing to do for a player that did not leave the display)
      if (const auto player = Player())
        player->TakeDisplay();
      CLog::Log(LOGINFO, "Display switch: over, the picture is on {}",
                m_DRM->GetConnector() ? m_DRM->GetConnector()->GetName() : "no output");
      return;
  }
}

void CWinSystemGbm::AskDisplaySwitch()
{
  auto* gui = CServiceBroker::GetGUI();
  auto* question =
      gui ? gui->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO) : nullptr;
  bool stay = false;
  if (question && !question->IsDialogRunning())
  {
    std::string text = Text(66483, m_switchToName, m_switchFromName);
    StringUtils::Replace(text, "{2}", std::to_string(DISPLAY_SWITCH::ASK_SECONDS));
    // (so that IsAutoClosed() tells of this time: nothing else puts it back)
    question->Reset();
    // The button that has the focus is "Go back", as for a change of resolution: only a press of
    // "Stay here" keeps the picture there. (The steps of the switch go on meanwhile: the display
    // may go, the key may be pressed again.)
    stay = CGUIDialogYesNo::ShowAndGetInput(
               CVariant{Text(66482)}, CVariant{text},
               CVariant{CGUIUtils::GetHadesString(63206, 57826)},
               CVariant{CGUIUtils::GetHadesString(59982, 51707)}, CVariant{""},
               DISPLAY_SWITCH::ASK_SECONDS * 1000) == CGUIDialogYesNo::DIALOG_RESULT_YES;
    if (g_application.IsStopping())
      return;
    gui = CServiceBroker::GetGUI();
    question =
        gui ? gui->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO) : nullptr;
    if (question && question->IsAutoClosed())
      m_switchUnanswered = true;
  }

  CLog::Log(LOGINFO, "Display switch: {}",
            stay                 ? "the user sees the picture: it stays"
            : m_switchUnanswered ? "nobody answered: the picture goes back"
                                 : "the user does not keep it: the picture goes back");
  bool started = false;
  if (stay)
    DisplaySeen(true);
  else
  {
    // (a display that fell asleep under the question moves nowhere)
    if (const auto power =
            CServiceBroker::GetAppComponents().GetComponent<CApplicationPowerHandling>())
      power->WakeUpScreenSaverAndDPMS();
    // What was started under the question, from a phone, is on the display that is left: it goes
    // back too, or ends where it cannot
    const auto player = Player();
    if (player && player->IsPlayingVideo() && !player->HasLeftDisplay())
    {
      started = player->LeaveDisplay();
      const auto messenger = CServiceBroker::GetAppMessenger();
      if (!started && messenger)
        messenger->PostMsg(TMSG_MEDIA_STOP);
    }
  }
  m_displaySwitch.Answered(stay, started, NowMs());
}

bool CWinSystemGbm::DisplaySeen(bool remember)
{
  if (!m_displaysSeenRead)
  {
    m_displaysSeenRead = true;
    m_displaysSeen.Parse(KODI::UTILS::ReadSmallFile(DISPLAYS_SEEN_FILE, 64 * 1024));
  }
  // (with its output: two of the same model say the same of themselves, and a display that shows the
  // picture on one cable may not on another)
  const std::string key = DisplayWaitKey();
  if (!remember)
    return !key.empty() && m_displaysSeen.Of(key).has_value();
  // (written only for one that is new: the order of those kept is of no use here)
  if (key.empty() || m_displaysSeen.Of(key) || !m_displaysSeen.Remember(key, "seen"))
    return true;

  const std::string text = m_displaysSeen.Text();
  const std::string temporary = std::string(DISPLAYS_SEEN_FILE) + ".new";
  XFILE::CFile file;
  bool written = file.OpenForWrite(temporary, true) &&
                 file.Write(text.data(), text.size()) == static_cast<ssize_t>(text.size());
  file.Close();
  written = written && XFILE::CFile::Rename(temporary, DISPLAYS_SEEN_FILE);
  if (!written)
    CLog::Log(LOGWARNING, "Display switch: {} could not be written: the question comes again after "
                          "a restart",
              DISPLAYS_SEEN_FILE);
  return true;
}
