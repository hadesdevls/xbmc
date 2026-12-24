/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Displays.h"
#include "Parts.h"
#include "ServiceBroker.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPowerHandling.h"
#include "dialogs/GUIDialogYesNo.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "messaging/helpers/DialogHelper.h"
#include "settings/HadesSafeSignal.h"
#include "settings/HadesSafeSignalKodi.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "threads/Timer.h"
#include "utils/PlayerInfoPublishing.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"
#ifdef HAVE_GBM
#include "windowing/gbm/WinSystemGbm.h"
#include "windowing/gbm/drm/DRMAtomic.h"
#include "windowing/gbm/drm/LinkStatus.h"
#endif

#include <chrono>
#include <fstream>
#include <memory>
#include <optional>
#include <string>

#include <unistd.h>

using namespace std::chrono_literals;

/*!
 * \file
 * \brief "The TV shows nothing" of the page: what there is to know of the screens, and what can be done about it, from
 *        the softest to the strongest. The safe picture itself is of the settings (settings/HadesSafeSignalKodi.h).
 */
namespace HADESWEB::PARTS
{
namespace
{
namespace SAFE = KODI::SETTINGS::SAFE_SIGNAL;

//! The output is off for this long when the link is made again: as long as a TV takes to see that the signal went
constexpr auto LINK_OFF = 1500ms;
//! A film that went on for this long with the same signal was seen
constexpr int64_t SEEN_MS = 10 * 60 * 1000;

std::unique_ptr<CTimer> g_link;

//! What is asked at the TV about the safe picture, and what was said of it from a phone
enum class Said
{
  NOTHING,
  BACK,
  KEEP,
  LATER,
};
bool g_safeAsks = false;
Said g_safeSaid = Said::NOTHING;

struct Film
{
  int64_t since{0};
  std::string signal;
};
std::optional<Film> g_film;

std::shared_ptr<CApplicationPlayer> Player()
{
  return CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
}

std::shared_ptr<CApplicationPowerHandling> Power()
{
  return CServiceBroker::GetAppComponents().GetComponent<CApplicationPowerHandling>();
}

#ifdef HAVE_GBM
KODI::WINDOWING::GBM::CWinSystemGbm* Gbm()
{
  return dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbm*>(CServiceBroker::GetWinSystem());
}
#endif

CVariant Facts()
{
  CVariant out(CVariant::VariantTypeObject), displays(CVariant::VariantTypeArray);
  std::string used;
#ifdef HAVE_GBM
  using namespace KODI::WINDOWING::GBM;
  if (auto* gbm = Gbm())
    if (const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(gbm->GetDrm()))
    {
      const auto ago = [](std::chrono::steady_clock::time_point then)
      { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - then).count(); };
      const auto refused = gbm->ModesetRefusedAt(), made = drm->LastModesetAt();
      if (made)
        out["since"] = static_cast<int64_t>(ago(*made));
      if (refused)
        out["refused"] = static_cast<int64_t>(ago(*refused));
      if (auto* connector = drm->GetConnector())
      {
        used = connector->GetName();
        if (const auto bad = connector->GetPropertyEnumValue(LINK_STATUS::PROPERTY, "Bad"))
          out["bad"] = connector->ReadPropertyValue(LINK_STATUS::PROPERTY) == bad;
      }
    }
#endif
  for (const Display& one : Displays())
  {
    CVariant display(CVariant::VariantTypeObject);
    display["out"] = one.output;
    display["name"] = one.name;
    display["on"] = one.connected;
    display["used"] = used.empty() ? one.used : one.output == used;
    display["sleeps"] = one.sleeps;
    displays.push_back(std::move(display));
  }
  out["displays"] = std::move(displays);
  if (const auto power = Power())
  {
    out["sleeps"] = power->IsDPMSActive();
    out["saver"] = power->IsInScreenSaver();
  }
  // (the same details as the player information, that are only made while somebody reads them)
  if (auto* home = CServiceBroker::GetGUI()->GetWindowManager().GetWindow(WINDOW_HOME))
  {
    home->SetPlayerInfoRequest(std::string(KODI::UTILS::PLAYERINFO::DETAIL_PREFIX) + "hades-web", true);
    for (const char* key : {"mode", "signal", "depth"})
      if (const std::string value = home->GetProperty(std::string("hades.out.") + key).asString(); !value.empty())
        out[key] = value;
  }
  out["other"] = !CServiceBroker::GetWinSystem()->SwitchDisplayLabel().empty();
  if (const auto seen = SAFE::SeenAnother())
    out["seen"] = *seen;
  out["plays"] = Player()->IsPlayingVideo();
  return out;
}

// ---- the safe picture

void CloseSafe(Said said)
{
  if (!g_safeAsks)
    return;
  g_safeSaid = said;
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  if (auto* dialog = manager.GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO); dialog && dialog->IsDialogRunning())
    dialog->Close(true);
}

void SafeBack()
{
  SAFE::PutBack();
  SettingsChanged();
  if (!LooksWell("safe", ""))
  {
    SAFE::Put();
    SettingsChanged();
    return AskSafe();
  }
  SAFE::Forget();
  SAFE::Seen();
}

void SafeStays()
{
  SAFE::Forget();
  SAFE::Seen();
  SettingsChanged();
  CLog::Log(LOGINFO, "Safe picture: it stays");
}

void SafeNow(const CAnswer& answer)
{
  if (OnTrial())
    return answer(KeepSetting(false)); // (what is on trial now goes back first: that may be all)
  const bool plays = Player()->IsPlayingVideo(), was = SAFE::On();
  // (its picture is the one that is not seen)
  if (plays)
    g_application.StopPlaying();
  const int others = SAFE::Put();
  CLog::Log(LOGINFO, "Safe picture: asked for from a phone: {} settings are others now", others);
  if (others == 0 && !was)
    SAFE::Forget(); // (it was there already: there is nothing to go back to)
  answer(others > 0 || (others == 0 && plays) ? Result::DONE : Result::NOTHING);
  SettingsChanged();
  AskSafe();
}

void Safe(int what, const CAnswer& answer)
{
  if (what == 1)
    return SafeNow(answer);
  if (!SAFE::On())
    return answer(Result::NOTHING);
  if (OnTrial())
    return answer(Result::QUESTION);
  answer(Result::DONE);
  // (the question at the TV does it, once it is closed: it is not left under another one)
  if (g_safeAsks)
    return CloseSafe(what == 0 ? Said::BACK : Said::KEEP);
  what == 0 ? SafeBack() : SafeStays();
}

// ---- the others

void Last(const CAnswer& answer)
{
  if (!SAFE::SeenAnother())
    return answer(Result::NOTHING);
  if (OnTrial())
    return answer(KeepSetting(false));
  CloseSafe(Said::LATER);
  if (Player()->IsPlayingVideo())
    g_application.StopPlaying();
  answer(SAFE::PutSeen() ? Result::DONE : Result::NOTHING);
  CLog::Log(LOGINFO, "The signal that was seen last is back, asked for from a phone");
  SettingsChanged();
}

//! The output off and on again: for the TV, the cable taken out and put back
void Link(const CAnswer& answer)
{
  const auto power = Power();
  const auto wake = [power]
  {
    if (power->IsDPMSActive())
      power->ToggleDPMS(true);
  };
  if (power->IsDPMSActive())
  {
    // (it slept: that was it)
    wake();
    return answer(Result::DONE);
  }
  if (!power->ToggleDPMS(false) || !power->IsDPMSActive())
    return answer(Result::NOTHING);
  answer(Result::DONE);
  CLog::Log(LOGINFO, "The output is off and on again, asked for from a phone");
  g_link = std::make_unique<CTimer>([wake] { OnApplication(wake); });
  g_link->Start(LINK_OFF);
}

void Other(const CAnswer& answer)
{
  auto* system = CServiceBroker::GetWinSystem();
  if (!system || system->SwitchDisplayLabel().empty())
    return answer(Result::NOTHING);
  if (OnTrial())
    return answer(Result::QUESTION);
  CloseSafe(Said::LATER);
  answer(Result::DONE);
  // (once the question that was closed is gone; it asks by itself whether the picture is seen there)
  OnApplication(
      []
      {
        if (auto* now = CServiceBroker::GetWinSystem())
          now->SwitchDisplay();
      });
}

void SeenOrNot(bool seen, const CAnswer& answer)
{
  const Result asked = KeepSetting(seen);
  if (asked == Result::NOTHING && seen)
    SAFE::Seen();
  answer(asked == Result::NOTHING && seen ? Result::DONE : asked);
}

//! Kodi as it comes, in LibreELEC's safe mode: what there was is beside, and it is back when Kodi starts again
bool CleanStart()
{
  static const bool clean = []
  {
    std::ifstream file("/storage/.config/boot.status");
    std::string state;
    std::getline(file, state);
    return state == "SAFE" && access("/storage/.kodi.FAILED", F_OK) == 0;
  }();
  return clean;
}
} // namespace

/*!
 * \brief Asks at the TV, that shows the safe picture, what is to be done with it: now, and each time that Kodi starts
 *        with it. A phone that administers the picture answers it too (Op::PICTURE_SAFE). Nothing waits for the answer.
 */
void AskSafe()
{
  if (!SAFE::On() || g_safeAsks)
    return;
  g_safeAsks = true;
  g_safeSaid = Said::NOTHING;
  OnApplication(
      []
      {
        using namespace KODI::MESSAGING;
        auto said = HELPERS::DialogResponse::CHOICE_CANCELLED;
        // (it is not written over another question: then it is asked when Kodi starts again)
        auto* gui = CServiceBroker::GetGUI();
        const auto* dialog = gui ? gui->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO) : nullptr;
        if (g_safeSaid == Said::NOTHING && dialog && !dialog->IsDialogRunning())
          said = HELPERS::ShowYesNoCustomDialog(CVariant{Text(67000)}, CVariant{Text(67001)}, CVariant{Text(67002)},
                                                CVariant{Text(67003)}, CVariant{Text(67004)});
        g_safeAsks = false;
        const Said what = g_safeSaid != Said::NOTHING                        ? g_safeSaid
                          : said == HELPERS::DialogResponse::CHOICE_NO  ? Said::BACK
                          : said == HELPERS::DialogResponse::CHOICE_YES ? Said::KEEP
                                                                        : Said::LATER;
        if (g_application.IsStopping() || !SAFE::On())
          return;
        if (what == Said::BACK)
          SafeBack();
        else if (what == Said::KEEP)
          SafeStays();
      });
}

void Screen(const Order& order, const CAnswer& answer)
{
  switch (order.op)
  {
    case Op::PICTURE_SAFE:
      return Safe(order.number, answer);
    case Op::SCREEN:
      return answer(Facts());
    case Op::SCREEN_LAST:
      return Last(answer);
    case Op::SCREEN_LINK:
      return Link(answer);
    case Op::SCREEN_OTHER:
      return Other(answer);
    case Op::SCREEN_SEEN:
      return SeenOrNot(order.number != 0, answer);
    default:
      return;
  }
}

void FilmBegins()
{
  if (Player()->IsPlayingVideo())
    g_film = {Clock(), SAFE::Signal()};
}

//! A film that somebody watched to here says that its signal is seen: it is what Op::SCREEN_LAST goes back to
void FilmEnds()
{
  if (g_film && Clock() - g_film->since >= SEEN_MS && SAFE::Signal() == g_film->signal)
    SAFE::Seen();
  g_film.reset();
}

void TellScreen(const Tell& tell)
{
  CVariant out(CVariant::VariantTypeObject);
#ifdef HAVE_GBM
  if (const auto* gbm = Gbm(); gbm && gbm->ModesetRefusedAt())
    out["refused"] = true;
#endif
  if (SAFE::On())
    out["safe"] = true;
  if (CleanStart())
    out["clean"] = true;
  tell("screen", Level::REMOTE, out);
  // (what who answers while Kodi does not says of it: here it does)
  tell("rescue", Level::GUEST, CVariant(CVariant::VariantTypeNull));
}

void StopScreen()
{
  if (g_link && g_link->Stop(true))
    OnApplication(
        []
        {
          if (const auto power = Power(); power && power->IsDPMSActive())
            power->ToggleDPMS(true);
        });
  g_link.reset();
  g_film.reset();
}

} // namespace HADESWEB::PARTS
