/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "SystemBuiltins.h"

#include "ServiceBroker.h"
#include "messaging/ApplicationMessenger.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#if defined(TARGET_LINUX)
#include "FileItem.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogSelect.h"
#include "guilib/GUIUtils.h"
#include "messaging/helpers/DialogHelper.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "threads/Event.h"

#include "platform/linux/HadesFirmwareBoot.h"

#include <memory>
#endif

/*! \brief Execute a system executable.
 *  \param params The parameters.
 *  \details params[0] = The path to the executable.
 *
 *  Set the template parameter Wait to true to wait for execution exit.
 */
  template<int Wait=0>
static int Exec(const std::vector<std::string>& params)
{
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_MINIMIZE);
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_EXECUTE_OS, Wait, -1, nullptr, params[0]);

  return 0;
}

/*! \brief Hibernate system.
 *  \param params (ignored)
 */
static int Hibernate(const std::vector<std::string>& params)
{
  // Hades: who asked for it (a power menu of the skin, a key, an add-on, ExecuteBuiltin)
  CLog::Log(LOGINFO, "Power: hibernate, asked by the builtin Hibernate()");
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_HIBERNATE);

  return 0;
}

/*! \brief Inhibit idle shutdown timer.
 *  \param params The parameters.
 *  \details params[0] = "true" to inhibit shutdown timer (optional).
 */
static int InhibitIdle(const std::vector<std::string>& params)
{
  bool inhibit = (params.size() == 1 && StringUtils::EqualsNoCase(params[0], "true"));
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_INHIBITIDLESHUTDOWN, inhibit);

  return 0;
}

/*! \brief Minimize application.
 *  \param params (ignored)
 */
static int Minimize(const std::vector<std::string>& params)
{
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_MINIMIZE);

  return 0;
}

/*! \brief Powerdown system.
 *  \param params (ignored)
 */
static int Powerdown(const std::vector<std::string>& params)
{
  // Hades: who asked for it (a power menu of the skin, a key, an add-on, ExecuteBuiltin)
  CLog::Log(LOGINFO, "Power: power off, asked by the builtin Powerdown()");
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_POWERDOWN);

  return 0;
}

/*! \brief Quit application.
 *  \param params (ignored)
 */
static int Quit(const std::vector<std::string>& params)
{
  // Hades: who asked for it (a power menu of the skin, a key, an add-on, ExecuteBuiltin)
  CLog::Log(LOGINFO, "Power: quit Kodi, asked by the builtin Quit()");
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_QUIT);

  return 0;
}

/*! \brief Reboot system.
 *  \param params (ignored)
 */
static int Reboot(const std::vector<std::string>& params)
{
  // Hades: who asked for it (a power menu of the skin, a key, an add-on, ExecuteBuiltin)
  CLog::Log(LOGINFO, "Power: reboot, asked by the builtin Reboot()");
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RESTART);

  return 0;
}

/*! \brief Hades: restart into Windows, for the next start only.
 *  \param params (ignored)
 *  \details Sets BootNext of the UEFI firmware to its entry of Windows (no entry is made, and the boot order stays
 *  as it is) and reboots as Reboot does. When the firmware does not take it, the PC is not restarted, and a
 *  notification says so.
 */
static int RebootToWindows(const std::vector<std::string>& params)
{
#if defined(TARGET_LINUX)
  if (KODI::PLATFORM::LINUX::HADESBOOT::SetWindowsForNextStart())
  {
    CLog::Log(LOGINFO, "Power: reboot into Windows, asked by the builtin RebootToWindows()");
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RESTART);
    return 0;
  }
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning,
                                        CGUIUtils::GetHadesString(62240, 54240),
                                        CGUIUtils::GetHadesString(62241, 54241), 10000);
#endif
  return 0;
}

#if defined(TARGET_LINUX)
/*! \brief Hades: the system that RebootToOtherSystem restarts into: the only one, or the one chosen in a list.
 *  \return nullptr when there is none, or when the list was closed without an answer.
 */
static const KODI::PLATFORM::LINUX::HADESBOOT::OtherSystem* ChooseOtherSystem()
{
  const auto& systems = KODI::PLATFORM::LINUX::HADESBOOT::OtherSystems();
  if (systems.size() < 2)
    return systems.empty() ? nullptr : &systems.front();

  // (nothing is chosen beforehand: a list that something else closes restarts nothing)
  const auto request = std::make_shared<CGUIDialogSelect::Request>();
  request->heading = CGUIUtils::GetHadesString(62243, 54243);
  for (const auto& system : systems)
    request->items.emplace_back(std::make_shared<CFileItem>(system.name));
  CEvent never;
  const int shown = CServiceBroker::GetAppMessenger()->SendMsgAbortable(TMSG_GUI_DIALOG_SELECT, -1,
                                                                        -1, request, never);
  if (shown != 1 || request->selected.empty())
    return nullptr;
  const int chosen = request->selected.front();
  return chosen >= 0 && chosen < static_cast<int>(systems.size()) ? &systems[chosen] : nullptr;
}

// how long AskWhichSystem waits for an answer
constexpr int ASK_SECONDS = 15;
#endif

#if defined(TARGET_LINUX)
/*! \brief Hades: restart into one of the other systems, for RebootToOtherSystem and AskWhichSystem. One that nobody
 *  has allowed yet at the PC is explained first.
 */
static void RestartInto(const KODI::PLATFORM::LINUX::HADESBOOT::OtherSystem& system,
                        const char* builtin)
{
  const std::string heading =
      StringUtils::Format(CGUIUtils::GetHadesString(62242, 54242), system.name);
  if (!system.allowed &&
      KODI::MESSAGING::HELPERS::ShowYesNoDialogText(
          heading, StringUtils::Format(CGUIUtils::GetHadesString(62244, 54244), system.name)) !=
          KODI::MESSAGING::HELPERS::DialogResponse::CHOICE_YES)
    return;
  if (KODI::PLATFORM::LINUX::HADESBOOT::PrepareOtherSystem(system))
  {
    CLog::Log(LOGINFO,
              "Power: reboot into another system, asked by the builtin {}()", builtin);
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RESTART);
    return;
  }
  CGUIDialogKaiToast::QueueNotification(
      CGUIDialogKaiToast::Warning, heading,
      StringUtils::Format(CGUIUtils::GetHadesString(62245, 54245), system.name), 10000);
}
#endif

/*! \brief Hades: restart into another system of the PC (SteamOS, another Linux), for the next start only.
 *  \param params (ignored)
 *  \details As RebootToWindows, with the system chosen in a list where there are several. One that nobody has allowed
 *  yet at the PC (the seal of the system lets no program choose it) is explained first, with "No" as the answer
 *  beforehand; with a yes, the PC restarts, asks for it on its screen, and goes on to that system.
 */
static int RebootToOtherSystem(const std::vector<std::string>& params)
{
#if defined(TARGET_LINUX)
  if (const auto* system = ChooseOtherSystem())
    RestartInto(*system, "RebootToOtherSystem");
  else
    CLog::Log(LOGINFO, "Hades boot: RebootToOtherSystem(): no system chosen, or none to choose");
#endif
  return 0;
}

/*! \brief Hades: ask which system of the PC to use: this one, Windows or another.
 *  \param params (ignored)
 *  \details What "Ask which system when Hades starts" shows once the menus are there. This system is the first of the
 *  list, and it goes on when nobody answers: an empty room never restarts a PC. The seconds left are in the heading, and
 *  begin again with every key. The others are those of RebootToWindows and RebootToOtherSystem, and start as they do.
 */
static int AskWhichSystem(const std::vector<std::string>& params)
{
#if defined(TARGET_LINUX)
  const bool windows = KODI::PLATFORM::LINUX::HADESBOOT::CanRebootToWindows();
  const auto& others = KODI::PLATFORM::LINUX::HADESBOOT::OtherSystems();
  if (!windows && others.empty())
  {
    CLog::Log(LOGINFO, "Hades boot: AskWhichSystem(): there is no other system to choose");
    return 0;
  }
  const auto request = std::make_shared<CGUIDialogSelect::Request>();
  // (names, the same in every language)
  request->items.emplace_back(std::make_shared<CFileItem>("LibreELEC Hades"));
  if (windows)
    request->items.emplace_back(std::make_shared<CFileItem>("Windows"));
  for (const auto& system : others)
    request->items.emplace_back(std::make_shared<CFileItem>(system.name));
  // (nothing is chosen beforehand: a list that closes by itself, or that something else closes, restarts nothing)
  request->countdown = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(66262);
  request->heading = StringUtils::Format(request->countdown, ASK_SECONDS);
  request->autoClose = ASK_SECONDS * 1000;
  CEvent never;
  const int shown = CServiceBroker::GetAppMessenger()->SendMsgAbortable(TMSG_GUI_DIALOG_SELECT, -1,
                                                                        -1, request, never);
  int chosen = shown == 1 && !request->selected.empty() ? request->selected.front() : 0;
  if (chosen <= 0)
  {
    CLog::Log(LOGINFO, "Hades boot: AskWhichSystem(): this system goes on");
    return 0;
  }
  if (windows && --chosen == 0)
    return RebootToWindows(params);
  if (chosen <= static_cast<int>(others.size()))
    RestartInto(others[chosen - 1], "AskWhichSystem");
#endif
  return 0;
}

/*! \brief Restart application.
 *  \param params (ignored)
 */
static int RestartApp(const std::vector<std::string>& params)
{
  // Hades: who asked for it (a power menu of the skin, a key, an add-on, ExecuteBuiltin)
  CLog::Log(LOGINFO, "Power: restart Kodi, asked by the builtin RestartApp()");
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RESTARTAPP);

  return 0;
}

/*! \brief Activate screensaver.
 *  \param params (ignored)
 */
static int ActivateScreensaver(const std::vector<std::string>& params)
{
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_ACTIVATESCREENSAVER);

  return 0;
}

/*! \brief Reset screensaver.
 *  \param params (ignored)
 */
static int ResetScreensaver(const std::vector<std::string>& params)
{
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RESETSCREENSAVER);

  return 0;
}

/*! \brief Inhibit screensaver.
 *  \param params The parameters.
 *  \details params[0] = "true" to inhibit screensaver (optional).
 */
static int InhibitScreenSaver(const std::vector<std::string>& params)
{
  bool inhibit = (params.size() == 1 && StringUtils::EqualsNoCase(params[0], "true"));
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_INHIBITSCREENSAVER, inhibit);

  return 0;
}

/*! \brief Shutdown system.
 *  \param params (ignored)
 */
static int Shutdown(const std::vector<std::string>& params)
{
  // Hades: who asked for it (a power menu of the skin, a key, an add-on, ExecuteBuiltin)
  CLog::Log(LOGINFO, "Power: the shutdown function, asked by the builtin Shutdown()");
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_SHUTDOWN);

  return 0;
}

/*! \brief Suspend system.
 *  \param params (ignored)
 */
static int Suspend(const std::vector<std::string>& params)
{
  // Hades: who asked for it (a power menu of the skin, a key, an add-on, ExecuteBuiltin)
  CLog::Log(LOGINFO, "Power: suspend, asked by the builtin Suspend()");
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_SUSPEND);

  return 0;
}


// Note: For new Texts with comma add a "\" before!!! Is used for table text.
//
/// \page page_List_of_built_in_functions
/// \section built_in_functions_15 System built-in's
///
/// -----------------------------------------------------------------------------
///
/// \table_start
///   \table_h2_l{
///     Function,
///     Description }
///   \table_row2_l{
///     <b>`ActivateScreensaver`</b>
///     ,
///     Starts the screensaver
///   }
///   \table_row2_l{
///     <b>`ResetScreensaver`</b>
///     ,
///     Resets the screensaver timer and dismisses the screensaver if it is
///     already active.
///   }
///   \table_row2_l{
///     <b>`InhibitScreensaver(yesNo)`</b>
///     ,
///     Inhibit the screensaver
///     @param[in] yesNo   value with "true" or "false" to inhibit or allow screensaver (leaving empty defaults to false)
///   }
///   \table_row2_l{
///     <b>`Hibernate`</b>
///     ,
///     Hibernate (S4) the System
///   }
///   \table_row2_l{
///     <b>`InhibitIdleShutdown(true/false)`</b>
///     ,
///     Prevent the system to shutdown on idle.
///     @param[in] value                 "true" to inhibit shutdown timer (optional).
///   }
///   \table_row2_l{
///     <b>`Minimize`</b>
///     ,
///     Minimizes Kodi
///   }
///   \table_row2_l{
///     <b>`Powerdown`</b>
///     ,
///     Powerdown system
///   }
///   \table_row2_l{
///     <b>`Quit`</b>
///     ,
///     Quits Kodi
///   }
///   \table_row2_l{
///     <b>`Reboot`</b>
///     ,
///     Cold reboots the system (power cycle)
///   }
///   \table_row2_l{
///     <b>`RebootToWindows`</b>
///     ,
///     LibreELEC Hades: reboots into Windows, for the next start only (BootNext of the UEFI firmware). The PC is not
///     restarted when the firmware does not take it.
///   }
///   \table_row2_l{
///     <b>`RebootToOtherSystem`</b>
///     ,
///     LibreELEC Hades: reboots into another system of the PC (SteamOS, another Linux), for the next start only. Where
///     there are several, a list asks which. One that nobody has allowed yet at the PC is asked for there first.
///   }
///   \table_row2_l{
///     <b>`AskWhichSystem`</b>
///     ,
///     LibreELEC Hades: asks which system of the PC to use (this one, Windows or another), as "Ask which system when
///     Hades starts" does. This one goes on when nobody answers in 15 seconds.
///   }
///   \table_row2_l{
///     <b>`Reset`</b>
///     ,
///     Reset the system (same as reboot)
///   }
///   \table_row2_l{
///     <b>`Restart`</b>
///     ,
///     Restart the system (same as reboot)
///   }
///   \table_row2_l{
///     <b>`RestartApp`</b>
///     ,
///     Restarts Kodi (only implemented under Windows and Linux)
///   }
///   \table_row2_l{
///     <b>`ShutDown`</b>
///     ,
///     Trigger default Shutdown action defined in System Settings
///   }
///   \table_row2_l{
///     <b>`Suspend`</b>
///     ,
///     Suspends (S3 / S1 depending on bios setting) the System
///   }
///   \table_row2_l{
///     <b>`System.Exec(exec)`</b>
///     ,
///     Execute shell commands
///     @param[in] exec                  The path to the executable
///   }
///   \table_row2_l{
///     <b>`System.ExecWait(exec)`</b>
///     ,
///     Execute shell commands and freezes Kodi until shell is closed
///     @param[in] exec                  The path to the executable
///   }
/// \table_end
///

CBuiltins::CommandMap CSystemBuiltins::GetOperations() const
{
  return {{"activatescreensaver", {"Activate Screensaver", 0, ActivateScreensaver}},
          {"resetscreensaver", {"Reset Screensaver", 0, ResetScreensaver}},
          {"hibernate", {"Hibernates the system", 0, Hibernate}},
          {"inhibitidleshutdown", {"Inhibit idle shutdown", 0, InhibitIdle}},
          {"inhibitscreensaver", {"Inhibit Screensaver", 0, InhibitScreenSaver}},
          {"minimize", {"Minimize Kodi", 0, Minimize}},
          {"powerdown", {"Powerdown system", 0, Powerdown}},
          {"quit", {"Quit Kodi", 0, Quit}},
          {"reboot", {"Reboot the system", 0, Reboot}},
          {"reboottowindows", {"Reboot into Windows, once (Hades)", 0, RebootToWindows}},
          {"reboottoothersystem",
           {"Reboot into another system of the PC, once (Hades)", 0, RebootToOtherSystem}},
          {"askwhichsystem", {"Ask which system of the PC to use (Hades)", 0, AskWhichSystem}},
          {"reset", {"Reset the system (same as reboot)", 0, Reboot}},
          {"restart", {"Restart the system (same as reboot)", 0, Reboot}},
          {"restartapp", {"Restart Kodi", 0, RestartApp}},
          {"shutdown", {"Shutdown the system", 0, Shutdown}},
          {"suspend", {"Suspends the system", 0, Suspend}},
          {"system.exec", {"Execute shell commands", 1, Exec<0>}},
          {"system.execwait",
           {"Execute shell commands and freezes Kodi until shell is closed", 1, Exec<1>}}};
}
