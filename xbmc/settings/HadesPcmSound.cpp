/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HadesPcmSound.h"

#include "HadesPcmMenu.h"
#include "ServiceBroker.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAE.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "jobs/JobManager.h"
#include "messaging/ApplicationMessenger.h"
#include "settings/lib/Setting.h"
#include "utils/log.h"

namespace AE::SOUND
{
namespace
{
using MENU::Label;

template<class Kind>
void Restore(Control<Kind>& control, std::string_view what)
{
#if defined(TARGET_LINUX)
  const auto session = control.Get().session;
  // (what this user chose a moment before signing out may still be on its way)
  if (!MENU::Saves<Kind>().Write())
    CLog::Log(LOGWARNING, "PCM sound: the last change of the {} cannot be saved", what);
  const auto file = MENU::FileOf<Kind>({});
  auto saved = LoadChoice<Kind>(file);
  std::vector<std::string> damaged;
  auto own = LoadOwn<Kind>(file, damaged);
  if (saved.damaged)
    damaged.push_back(file);
  for (const auto& path : damaged)
    CLog::Log(LOGWARNING, "PCM sound: {} is damaged and is not used", path);
  const auto outputs = own.size();
  if ((!saved.choice.filters && outputs == 0) ||
      !control.Restore(session, std::move(saved.choice), std::move(own)))
    return;
  const auto state = control.Get();
  CLog::Log(LOGINFO, "PCM sound: {} {}{}", what, state.choice.on ? "on" : "off",
            outputs == 0 ? std::string()
                         : StringUtils::Format(", {} for this output. Outputs with their own: {}",
                                               state.own              ? "its own"
                                               : state.choice.filters ? "the general one"
                                                                      : "none",
                                               outputs));
#endif
}

// The computer cannot do the correction of the room in time: the user hears why the sound is
// as it was, and the film does not stop.
void RoomTrouble(Chain::Trouble trouble, unsigned int sampleRate)
{
  // (from the thread of the engine, which cannot wait for any of this)
  CServiceBroker::GetJobManager()->Submit(
      [trouble, sampleRate]
      {
        auto text = Label(66585, StringUtils::Format("{:g}", sampleRate / 1000.));
        if (trouble == Chain::Trouble::TOO_SLOW)
        {
          auto* engine = MENU::Engine();
          if (!engine)
            return;
          const auto state = engine->Room().Get();
          if (!state.choice.on)
            return;
          if (!MENU::SaveSoon<ROOM::Correction>(
                  engine->Room().Set(state.session, state.Whose(), {state.choice.filters, false})))
            return;
          text = Label(66586);
        }
        CLog::Log(LOGWARNING, "PCM sound: the room correction takes too long at {} Hz{}",
                  sampleRate,
                  trouble == Chain::Trouble::TOO_SLOW ? ", and is now off" : ", and is not used");
        CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning, Label(66560), text,
                                              10000, false);
      });
}

bool Passthrough(ActiveAE::CActiveAE& engine)
{
  AEAudioFormat format;
  return engine.GetCurrentSinkFormat(format) && format.m_dataFormat == AE_FMT_RAW;
}
} // namespace

CPcmSoundSettings& CPcmSoundSettings::GetInstance()
{
  static CPcmSoundSettings callbacks;
  return callbacks;
}

void CPcmSoundSettings::OnSettingAction(const std::shared_ptr<const CSetting>& setting)
{
  if (setting && setting->GetId() == SETTING)
    ShowPcmSound();
}

PcmSoundOn PcmSoundNow()
{
  auto* engine = MENU::Engine();
  if (!engine)
    return {};
  return {engine->Equalizer().Get().choice.on, engine->Room().Get().choice.on,
          engine->Speakers().Get().choice.on};
}

std::string PcmSoundState()
{
  if (!MENU::Engine())
    return {};
  const PcmSoundOn now = PcmSoundNow();
  return Label(now.equalizer || now.room || now.speakers ? 16041 : 351);
}

void ShowPcmSound()
{
  const auto messenger = CServiceBroker::GetAppMessenger();
  if (!messenger || !messenger->IsProcessThread())
    return;
  // A modal selection pumps messages and can receive another action.
  static bool open = false;
  if (open)
    return;
  struct Scope
  {
    Scope() { open = true; }
    ~Scope() { open = false; }
  } scope;

  const auto session = MENU::UserNow();
  int row = 0;
  while (session && session == MENU::SessionNow())
  {
    auto* engine = MENU::Engine();
    if (!engine)
      return;
    const auto line = [](uint32_t name, const auto& control, uint32_t what)
    { return MENU::Row{MENU::WithState(Label(name), control.Get().choice.on), Label(what)}; };
    row = MENU::Select(Label(66700),
                       {line(65838, engine->Equalizer(), 66702),
                        line(66560, engine->Room(), 66561),
                        line(66703, engine->Speakers(), 66704),
                        {Label(66705), Passthrough(*engine) ? Label(66707) : std::string()}},
                       row);
    switch (row)
    {
      case 0:
        MENU::EqualizerMenu(session);
        break;
      case 1:
        MENU::RoomMenu(session);
        break;
      case 2:
        MENU::SpeakersMenu(session);
        break;
      case 3:
        MENU::Say(Label(66705), Label(66706, Label(348)));
        break;
      default:
        return;
    }
  }
}

void EnterProfile()
{
  auto* engine = MENU::Engine();
  if (!engine)
    return;
  engine->OnChainTrouble(&RoomTrouble);
  Restore(engine->Equalizer(), "equalizer");
  Restore(engine->Room(), "room correction");
  Restore(engine->Speakers(), "speakers");
}

void LeaveProfile()
{
  auto* engine = MENU::Engine();
  if (!engine)
    return;
  engine->Equalizer().Leave();
  engine->Room().Leave();
  engine->Speakers().Leave();
}
} // namespace AE::SOUND
