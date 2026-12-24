/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WebKey.h"

#include "HadesWeb.h"
#include "Parts.h"
#include "ServiceBroker.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogYesNo.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "messaging/helpers/DialogHelper.h"
#include "threads/Timer.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <chrono>
#include <memory>
#include <string>

#include <fcntl.h>
#include <unistd.h>

using namespace std::chrono_literals;

namespace HADESWEB::KEY
{
namespace
{
constexpr const char* UNIT = "hades-key.service"; //!< its door goes with it
constexpr auto EACH = 5s;

std::unique_ptr<CTimer> g_watch;
bool g_toldOfKey = false;

bool FilmPlays()
{
  return CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>()->IsPlayingVideo();
}

/*!
 * \brief Whoever is at the TV is told once each time that Kodi starts, when there is somebody to see it: not over a film,
 *        nor over another question
 */
void Look()
{
  if (!g_watch || g_application.IsStopping())
    return;
  if (access(LOCK, F_OK) != 0)
    return g_watch.reset();
  // (it is written in its place: read half written, it is read again)
  const auto lock = Now();
  if (!lock || FilmPlays())
    return;
  if (lock->phones.All().empty())
  {
    if (lock->secret && !g_toldOfKey)
      CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, PARTS::Text(67005),
                                            PARTS::Text(67009), 15000);
    g_toldOfKey = true;
    return;
  }
  auto* gui = CServiceBroker::GetGUI();
  const auto* dialog = gui ? gui->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO) : nullptr;
  if (!dialog || dialog->IsDialogRunning())
    return;
  g_watch.reset();
  const std::string& name = lock->phones.All().front().name;
  // (whose phone it is stays out of the log, which is shared: the TV asks, and says it there)
  CLog::Log(LOGINFO, "Hades in the browser: a phone is in with a key from the boot partition");
  using namespace KODI::MESSAGING;
  const auto said = HELPERS::ShowYesNoDialogText(
      CVariant{PARTS::Text(67005)},
      CVariant{StringUtils::Format(PARTS::Text(67006), name.empty() ? PARTS::Text(66321) : name)},
      CVariant{PARTS::Text(67007)}, CVariant{PARTS::Text(67008)});
  if (said == HELPERS::DialogResponse::CHOICE_YES)
    Remove();
}
} // namespace

void Watch()
{
  if (g_watch || access(LOCK, F_OK) != 0)
    return;
  g_watch = std::make_unique<CTimer>([] { PARTS::OnApplication(Look); });
  g_watch->Start(EACH, true);
}

void StopWatch()
{
  g_watch.reset();
}

std::optional<Lock> Now()
{
  const int file = open(LOCK, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  if (file < 0)
    return std::nullopt;
  std::string text(MOST_BYTES + 1, '\0');
  const ssize_t got = read(file, text.data(), text.size());
  close(file);
  if (got < 0)
    return std::nullopt;
  text.resize(static_cast<size_t>(got));
  return Read(text);
}

void Remove()
{
  // (first the file: where systemd does not answer, whoever counts the time finds no key and closes the door)
  if (unlink(LOCK) == 0)
    CLog::Log(LOGINFO, "Hades in the browser: the key from the boot partition, and its phone, are taken away");
  CHadesWeb::Unit(UNIT, false);
}

} // namespace HADESWEB::KEY
