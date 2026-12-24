/*
 *  Copyright (C) 2026 Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "BootOptions.h"

#include "GUIPassword.h"
#include "ServiceBroker.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "dialogs/GUIDialogBusy.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/helpers/DialogHelper.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingsManager.h"
#include "threads/IRunnable.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/gbm/WinSystemGbm.h"
#include "windowing/gbm/drm/DRMConnector.h"
#include "windowing/gbm/drm/DVDualMode.h"

#include <cerrno>
#include <cstring>
#include <fstream>
#include <set>

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace KODI::WINDOWING::GBM;
using namespace KODI::MESSAGING;
namespace BO = KODI::WINDOWING::GBM::BOOT_OPTION;

namespace
{

// (a setting that is being set to what the boot menus say is not acted on: OnSettingChanged() runs
// in the thread that sets it)
thread_local bool t_showing = false;

// The strings of these settings and messages are core ones, translated in Estuary from 52970 on
// (CGUIUtils::GetHadesString(), CGUIDialogSettingsBase::GetLocalizedString()); those of the sound
// behind a converter, 42160 and 42161, at 32978 and 32979
std::string Text(uint32_t core)
{
  if (core >= 62160 && core <= 62161)
    return CGUIUtils::GetHadesString(core, 52978 + (core - 62160));
  return CGUIUtils::GetHadesString(core, 52970 + (core - 61090));
}

// The question about HDR over the HDMI port of Intel graphics, and what was answered (never shown)
constexpr auto SETTING_HDR = CSettings::SETTING_VIDEOSCREEN_HADESHDRGMP;
constexpr auto SETTING_HDR_ASKED = CSettings::SETTING_VIDEOSCREEN_HADESHDRGMPASKED;

std::shared_ptr<CSettings> Settings()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  return component ? component->GetSettings() : nullptr;
}

void Remember(HDR_PACKET::Ask ask, const std::string& display)
{
  const auto settings = Settings();
  if (!settings)
    return;
  const std::string before = settings->GetString(SETTING_HDR_ASKED);
  const std::string now = HDR_PACKET::WithAnswer(before, ask, display);
  if (now == before)
    return;
  settings->SetString(SETTING_HDR_ASKED, now);
  settings->Save();
}

// What the running kernel has: /sys/module/<module>/parameters/<parameter>
const char* Running(const BO::Option& option)
{
  std::ifstream file(std::string("/sys/module/") + option.module + "/parameters/" +
                     option.parameter);
  std::string text;
  if (!file || !std::getline(file, text))
    return "unknown";
  return BO::RunningOf(text);
}

// A change of the boot menus, run while the busy dialog is shown
class CChange : public IRunnable
{
public:
  explicit CChange(std::vector<std::string> arguments) : m_arguments(std::move(arguments)) {}
  void Run() override { m_status = CBootOptions::Run(m_arguments, m_output, m_errors); }

  const std::vector<std::string> m_arguments;
  int m_status = -1;
  std::string m_output;
  std::string m_errors;
};

std::string Words(const std::string& text)
{
  std::string out = text;
  StringUtils::Replace(out, "\n", " | ");
  StringUtils::Trim(out);
  return out;
}

} // namespace

CBootOptions::~CBootOptions()
{
  Unregister();
}

void CBootOptions::Register()
{
  if (m_registered)
    return;
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings)
    return;
  std::set<std::string, std::less<>> ids;
  for (const auto& option : BO::OPTIONS)
    ids.insert(option.setting);
  settings->GetSettingsManager()->RegisterCallback(this, ids);
  m_registered = true;
}

void CBootOptions::Unregister()
{
  if (!m_registered)
    return;
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (settings)
    settings->GetSettingsManager()->UnregisterCallback(this);
  m_registered = false;
}

bool CBootOptions::Offers(std::string_view setting) const
{
  const BO::Option* offered = m_offered;
  return offered && setting == offered->setting;
}

BO::State CBootOptions::Ask(const BO::Option& option, std::string& said)
{
  std::string output;
  std::string errors;
  const int status = Run(BO::Arguments(option), output, errors);
  said = StringUtils::Format("exit status {}: {}{}{}", status, Words(output),
                             errors.empty() ? "" : " / ", Words(errors));
  return BO::StateOf(status, output);
}

void CBootOptions::Show(const BO::Option& option, bool on, bool byItself)
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  const auto setting = settings ? settings->GetSetting(option.setting) : nullptr;
  if (!setting || setting->GetType() != SettingType::Boolean)
    return;
  // (first the default: a setting that has its default follows it, without a word to anybody)
  std::static_pointer_cast<CSettingBool>(setting)->SetDefault(byItself);
  if (settings->GetBool(option.setting) == on)
    return;
  t_showing = true;
  settings->SetBool(option.setting, on);
  t_showing = false;
}

void CBootOptions::Read(CDRMConnector& connector)
{
  std::string name;
  const BO::Option* named = nullptr;
  // (as the kernel has it now: on a DisplayPort connector it follows each detect, linux-9892)
  if (const auto value = connector.ReadPropertyValue(BO::PROPERTY))
  {
    if (const auto enumName = connector.GetPropertyEnumName(BO::PROPERTY, *value))
      name = *enumName;
    named = BO::OfKernel(name);
  }
  if (!named)
  {
    m_offered = nullptr;
    if (!name.empty())
      CLog::Log(
          LOGINFO,
          "BootOption: {} names the kernel option {} ({}), which this Kodi has no setting for",
          connector.GetName(), name, BO::PROPERTY);
    else
      CLog::Log(
          LOGDEBUG,
          "BootOption: {} names no kernel option of the boot menus ({}): no setting is offered",
          connector.GetName(), BO::PROPERTY);
    return;
  }

  // Hades: ... on a DisplayPort connector, only behind a passive adaptor that says HDMI (OfferedOn())
  const bool displayPort = connector.GetType() == "DP";
  const std::optional<uint64_t> dualMode =
      displayPort && connector.SupportsProperty(DV_DUAL_MODE::PROPERTY)
          ? connector.ReadPropertyValue(DV_DUAL_MODE::PROPERTY)
          : std::nullopt;
  if (!BO::OfferedOn(*named, displayPort, dualMode))
  {
    m_offered = nullptr;
    CLog::Log(LOGINFO,
              "BootOption: {} names {} ({}), but no passive dual-mode adaptor that says HDMI is "
              "behind this DisplayPort output now ({} {}): the setting \"{}\" is not offered here",
              connector.GetName(), named->kernel, BO::PROPERTY, DV_DUAL_MODE::PROPERTY,
              dualMode ? std::to_string(*dualMode) : std::string("not readable"), named->setting);
    return;
  }

  std::string said;
  const BO::State state = Ask(*named, said);
  if (!BO::Offered(named, state))
  {
    m_offered = nullptr;
    CLog::Log(LOGWARNING,
              "BootOption: {} names {} ({}), but what the boot menus say of it cannot be told ({} "
              "{}: {}): the "
              "setting \"{}\" is not offered",
              connector.GetName(), named->kernel, BO::PROPERTY, BO::PROGRAM, named->kernel, said,
              named->setting);
    return;
  }
  // ... and what the card does by itself, which counts where nobody chose
  std::string byItself;
  if (const auto value = connector.ReadPropertyValue(BO::DEFAULT_PROPERTY))
    if (const auto enumName = connector.GetPropertyEnumName(BO::DEFAULT_PROPERTY, *value))
      byItself = *enumName;
  m_byItself = BO::ByItself(byItself);
  Show(*named, BO::ShownOn(state, m_byItself), m_byItself || named->fresh);
  m_offered = named;
  CLog::Log(LOGINFO,
            "BootOption: {} names {} ({}): the setting \"{}\" is offered; the boot menus start the "
            "system with it "
            "{}, the card has it {} by itself, and the running kernel has it {}",
            connector.GetName(), named->kernel, BO::PROPERTY, named->setting, BO::NameOf(state),
            m_byItself ? "on" : "off", Running(*named));
  if (state == BO::State::MIXED || state == BO::State::OTHER)
    CLog::Log(LOGWARNING,
              "BootOption: the entries of the boot menus do not all have {} the same way ({}): the "
              "setting shows it "
              "off, and turning it on or off writes it in every entry",
              named->kernel, BO::NameOf(state));
}

void CBootOptions::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (t_showing || !setting)
    return;
  const BO::Option* option = BO::OfSetting(setting->GetId());
  if (!option || setting->GetType() != SettingType::Boolean)
    return;
  const bool on = std::static_pointer_cast<const CSettingBool>(setting)->GetValue();

  CChange change(BO::Arguments(*option, on));
  CGUIDialogBusy::Wait(&change, 100, false);
  const BO::Outcome outcome = BO::OutcomeOf(change.m_status);
  CLog::Log(outcome == BO::Outcome::DONE ? LOGINFO : LOGERROR,
            "BootOption: {} turned {} in the boot menus: {} {} {} {}: exit status {}: {}{}{}",
            option->kernel, on ? "on" : "off", BO::PROGRAM, "option", option->kernel,
            on ? "on" : "off", change.m_status, Words(change.m_output),
            change.m_errors.empty() ? "" : " / ", Words(change.m_errors));

  const std::string heading = Text(option->label);
  if (outcome == BO::Outcome::DONE)
  {
    // (set by hand, or by a yes to the question: it is not offered again for this display)
    if (setting->GetId() == SETTING_HDR)
      Remember(HDR_PACKET::Ask::OFFER, m_display);
    CLog::Log(LOGINFO, "BootOption: {} applies from the next start (the running kernel has it {})",
              option->kernel, Running(*option));
    if (HELPERS::ShowYesNoDialogText(heading, Text(BO::MessageOf(outcome))) ==
        HELPERS::DialogResponse::CHOICE_YES)
    {
      CLog::Log(LOGINFO, "BootOption: the system restarts, as asked, for {}", option->kernel);
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RESTART);
    }
    return;
  }
  HELPERS::ShowOKDialogText(heading, Text(BO::MessageOf(outcome)));
  // the setting shows again what the boot menus say
  std::string said;
  const BO::State state = Ask(*option, said);
  CLog::Log(LOGINFO, "BootOption: the boot menus now have {} {} ({})", option->kernel,
            BO::NameOf(state), said);
  Show(*option, BO::ShownOn(state, m_byItself), m_byItself || option->fresh);
}

void CBootOptions::VideoEnded(const HDR_PACKET::Film& film, const std::string& display)
{
  m_display = display;
  const BO::Option* option = BO::OfSetting(SETTING_HDR);
  const auto settings = Settings();
  if (!option || !settings || !Offers(SETTING_HDR) ||
      settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESHDRASSDR) != 0) // (SDR by choice)
    return;
  const HDR_PACKET::Option now{true, settings->GetBool(SETTING_HDR),
                               std::string_view(Running(*option)) == "on"};
  const HDR_PACKET::Ask ask =
      HDR_PACKET::AskAfter(film, now, settings->GetString(SETTING_HDR_ASKED), display);
  if (ask == HDR_PACKET::Ask::NOTHING)
    return;
  const auto messenger = CServiceBroker::GetAppMessenger();
  if (!messenger)
    return;
  // (posted: the question blocks, and the end of a renderer is not the place for it; freed if Kodi
  // stops before it is run)
  struct Call
  {
    KODI::MESSAGING::ThreadMessageCallback message;
    CBootOptions* options;
    HDR_PACKET::Ask ask;
    std::string display;
  };
  auto* call = new Call{{}, this, ask, display};
  call->message.userptr = call;
  call->message.discard = [](void* data) { delete static_cast<Call*>(data); };
  call->message.callback = [](void* data)
  {
    const std::unique_ptr<Call> owned(static_cast<Call*>(data));
    // (the window system of then may be another one)
    const auto* gbm = dynamic_cast<CWinSystemGbm*>(CServiceBroker::GetWinSystem());
    if (gbm && gbm->IsBootOptions(owned->options))
      owned->options->AskHdr(owned->ask, owned->display);
  };
  messenger->PostMsg(TMSG_CALLBACK, -1, -1, &call->message);
}

void CBootOptions::AskHdr(HDR_PACKET::Ask ask, const std::string& display)
{
  const auto& components = CServiceBroker::GetAppComponents();
  const auto player = components.GetComponent<CApplicationPlayer>();
  const auto gui = CServiceBroker::GetGUI();
  const auto settings = Settings();
  // (another video already, or something else on the screen that waits for an answer: the end of the
  // next HDR video asks)
  if (g_application.IsStopping() || !settings || !gui || !player || player->IsPlaying() ||
      gui->GetWindowManager().HasModalDialog(true))
    return;
  const bool offer = ask == HDR_PACKET::Ask::OFFER;
  CLog::Log(LOGINFO, "BootOption: the user is asked whether to turn {} {} (display {})",
            offer ? "on" : "off", SETTING_HDR, display);
  // (the default button is "No", which changes nothing)
  const auto answer = HELPERS::ShowYesNoDialogText(
      Text(61090), CGUIUtils::GetHadesString(offer ? 64907 : 64908, offer ? 56907 : 56908));
  if (g_application.IsStopping() || answer == HELPERS::DialogResponse::CHOICE_CANCELLED)
    return;
  Remember(ask, display);
  const bool yes = answer == HELPERS::DialogResponse::CHOICE_YES;
  CLog::Log(LOGINFO, "BootOption: the user said {}", yes ? "yes" : "no");
  const auto setting = settings->GetSetting(SETTING_HDR);
  if (!yes || !setting || !g_passwordManager.CheckSettingLevelLock(setting->GetLevel(), true))
    return;
  // (OnSettingChanged() writes the boot menus, and asks whether to restart)
  settings->SetBool(SETTING_HDR, offer);
  settings->Save();
}

int CBootOptions::Run(const std::vector<std::string>& arguments,
                      std::string& output,
                      std::string& errors)
{
  output.clear();
  errors.clear();
  if (arguments.empty())
    return -1;
  int out[2] = {-1, -1};
  int err[2] = {-1, -1};
  if (pipe2(out, O_CLOEXEC) != 0)
    return -1;
  if (pipe2(err, O_CLOEXEC) != 0)
  {
    close(out[0]);
    close(out[1]);
    return -1;
  }
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
  posix_spawn_file_actions_adddup2(&actions, out[1], 1);
  posix_spawn_file_actions_adddup2(&actions, err[1], 2);
  std::vector<char*> argv;
  for (const auto& a : arguments)
    argv.push_back(const_cast<char*>(a.c_str()));
  argv.push_back(nullptr);
  // (not the environment of Kodi, where add-ons put folders of their own into PATH and
  // LD_LIBRARY_PATH)
  char path[] = "PATH=/usr/bin:/usr/sbin";
  char locale[] = "LC_ALL=C";
  char* envp[] = {path, locale, nullptr};
  pid_t pid = -1;
  const int spawned = posix_spawn(&pid, argv[0], &actions, nullptr, argv.data(), envp);
  posix_spawn_file_actions_destroy(&actions);
  close(out[1]);
  close(err[1]);
  if (spawned != 0)
  {
    close(out[0]);
    close(err[0]);
    CLog::Log(LOGERROR, "BootOption: {} cannot be run: {}", argv[0], strerror(spawned));
    return -1;
  }
  // both outputs until they end (what the program says is short; read both so that neither fills
  // up)
  pollfd fds[2] = {{out[0], POLLIN, 0}, {err[0], POLLIN, 0}};
  std::string* into[2] = {&output, &errors};
  int open = 2;
  while (open > 0)
  {
    if (poll(fds, 2, -1) < 0)
    {
      if (errno == EINTR)
        continue;
      break;
    }
    for (int i = 0; i < 2; ++i)
    {
      if (fds[i].fd < 0 || !(fds[i].revents & (POLLIN | POLLHUP | POLLERR)))
        continue;
      char buffer[1024];
      const ssize_t n = read(fds[i].fd, buffer, sizeof(buffer));
      if (n > 0)
      {
        if (into[i]->size() < 65536)
          into[i]->append(buffer, static_cast<size_t>(n));
        continue;
      }
      if (n < 0 && errno == EINTR)
        continue;
      close(fds[i].fd);
      fds[i].fd = -1;
      --open;
    }
  }
  for (const auto& f : fds)
    if (f.fd >= 0)
      close(f.fd);
  int status = 0;
  pid_t ended;
  do
    ended = waitpid(pid, &status, 0);
  while (ended < 0 && errno == EINTR);
  if (ended < 0 || !WIFEXITED(status))
    return -1;
  return WEXITSTATUS(status);
}
