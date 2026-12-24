/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "HadesWeb.h"

#include "FileItem.h"
#include "GUIInfoManager.h"
#include "InputLevel.h"
#include "Parts.h"
#include "ServiceBroker.h"
#include "Told.h"
#include "Windows.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPowerHandling.h"
#include "application/ApplicationVolumeHandling.h"
#include "dialogs/GUIDialogBoxBase.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogKeyboardGeneric.h"
#include "dialogs/GUIDialogNumeric.h"
#include "guilib/GUIAudioManager.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIKeyboardFactory.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/guiinfo/GUIInfoLabel.h"
#include "input/InputManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "input/keyboard/Key.h"
#include "input/keymaps/ButtonTranslator.h"
#include "interfaces/AnnouncementManager.h"
#include "messaging/ApplicationMessenger.h"
#include "music/tags/MusicInfoTag.h"
#include "network/Network.h"
#include "peripherals/Peripherals.h"
#include "peripherals/devices/PeripheralCecAdapter.h"
#include "platform/linux/DBusMessage.h"
#include "platform/linux/DBusUtil.h"
#include "pvr/channels/PVRChannel.h"
#include "rescue/Helper.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/Event.h"
#include "utils/PlaybackSummary.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "video/VideoInfoTag.h"

#include <array>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <utility>

#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace HADESWEB;
using namespace KODI::MESSAGING;
using KODI::GUILIB::GUIINFO::CGUIInfoLabel;
using HADESWEB::PARTS::OnApplication;
using HADESWEB::PARTS::Text;

namespace
{
constexpr const char* KODI_SOCKET = "/run/hades-web/kodi.sock";
constexpr const char* PORTER = "hadesweb"; //!< its user (packages/mediacenter/hades-web of LibreELEC Hades)
constexpr const char* UNIT = "hades-web.socket";
constexpr const char* RESCUE = "hades-rescue.service"; //!< who answers while Kodi does not
//! Kodi stopped soon after its start (kodi-failed-notice of LibreELEC Hades): ...
constexpr const char* FAILED = "/run/kodi-failed-notice/count";
//! ... then it is at the door only once it has gone on for this long, or somebody at the TV turns the page on or lets a
//! phone in: a phone that asks what happens is not sent from one to the other at every start
constexpr int64_t AFTER_FAILING_MS = 60 * 1000;
constexpr int PORT = 8420;
//! How far the time of what plays may be from what a phone works out before it is told again
constexpr int64_t TIME_MAY_DIFFER = 700;
//! The chapters of what plays that the phones are told: with more, the pieces of the bar would be too thin to see
constexpr int MOST_CHAPTERS = 64;

//! Where the phones are kept: not in the profile, that a shared folder could show
std::string Folder()
{
  const char* home = std::getenv("HOME");
  return std::string(home && *home ? home : "/storage") + "/.cache/hades-web";
}

//! The page is on: the units of the port look for it (hades-web.socket), and Kodi's safe mode (kodi-config)
std::string Mark()
{
  return Folder() + "/on";
}

void MakeFolder()
{
  const std::string folder = Folder();
  mkdir(folder.substr(0, folder.rfind('/')).c_str(), 0755);
  mkdir(folder.c_str(), 0700);
  chmod(folder.c_str(), 0700);
}

//! The phones, and apart from them the keys for home automation: hades-rescue.service is given the first file
constexpr const char* PHONES = "/phones";
constexpr const char* KEYS = "/keys";

std::string ReadText(const char* name)
{
  std::ifstream file(Folder() + name, std::ios::binary);
  std::string text(std::istreambuf_iterator<char>(file), {});
  return text;
}

std::string ReadPhones()
{
  const std::string phones = ReadText(PHONES), both = phones + ReadText(KEYS);
  // (keys that cannot be read do not put the phones out)
  return both == phones || CPhones().Read(both) ? both : phones;
}

//! Whole or not at all, and only for root
bool WriteText(const char* file, std::string_view text)
{
  const std::string folder = Folder();
  MakeFolder();
  const std::string name = folder + file, next = name + ".new";
  unlink(next.c_str());
  const int fd = open(next.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0)
    return false;
  const bool good = write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size()) && fsync(fd) == 0;
  close(fd);
  if (!good || rename(next.c_str(), name.c_str()) != 0)
  {
    unlink(next.c_str());
    return false;
  }
  if (const int in = open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); in >= 0)
  {
    fsync(in);
    close(in);
  }
  return true;
}

bool WritePhones(const std::string& text)
{
  const auto [phones, keys] = InTwo(text);
  // (the keys hardly ever change, and that a phone was used is written down once an hour)
  const bool good = keys == ReadText(KEYS) || WriteText(KEYS, keys);
  return WriteText(PHONES, phones) && good;
}

std::shared_ptr<CApplicationPlayer> Player()
{
  return CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
}

std::shared_ptr<PERIPHERALS::CPeripheralCecAdapter> Receiver()
{
  // (what has the volume over HDMI: the TV or the receiver, when there is one)
  PERIPHERALS::PeripheralVector found;
  CServiceBroker::GetPeripherals().GetPeripheralsWithFeature(found, PERIPHERALS::FEATURE_CEC);
  for (const auto& one : found)
    if (const auto cec = std::static_pointer_cast<PERIPHERALS::CPeripheralCecAdapter>(one); cec->HasAudioControl())
      return cec;
  return nullptr;
}

//! What the TV has in front: the window and all that is over it
std::vector<InFront> InFrontNow()
{
  const auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  std::vector<InFront> front;
  std::vector<int> ids = manager.GetActiveDialogs();
  ids.push_back(manager.GetActiveWindow());
  for (const int id : ids)
  {
    const int window = id & WINDOW_ID_MASK;
    const bool made = window >= WINDOW_PYTHON_START && window <= WINDOW_PYTHON_END;
    front.push_back({window, !made                              ? Owner::KODI
                             : CInputLevel::IsOfSystem(window) ? Owner::SYSTEM_ADDON
                                                               : Owner::ADDON});
  }
  return front;
}

CGUIDialogNumeric* Numeric()
{
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  return manager.IsWindowActive(WINDOW_DIALOG_NUMERIC) ? manager.GetWindow<CGUIDialogNumeric>(WINDOW_DIALOG_NUMERIC) : nullptr;
}

bool AsksForText()
{
  return CGUIKeyboardFactory::isKeyboardActivated() || Numeric();
}

void Act(Level level, const CAction& action)
{
  CInputLevel::Next(level);
  CServiceBroker::GetGUI()->GetAudioManager().PlayActionSound(action.GetID());
  g_application.OnAction(action);
}

//! The action that this key of a remote control has in the window in front (the keymaps, the user's own too)
CAction OfKey(const std::string& key)
{
  const int window = CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindowOrDialog();
  const uint32_t code = KODI::KEYMAP::CButtonTranslator::TranslateString("R1", key);
  return CServiceBroker::GetInputManager().GetAction(window, CKey(code, 0u));
}

//! What is in front on the TV: a question by its own heading, that says more than the name of its window
std::string InWords(CGUIComponent& gui)
{
  auto& manager = gui.GetWindowManager();
  if (auto* dialog = dynamic_cast<CGUIDialogBoxBase*>(manager.GetWindow(manager.GetTopmostModalDialog())))
    if (const auto* heading = dialog->GetControl(1))
      if (const std::string text = CGUIInfoLabel::GetLabel(heading->GetDescription(), INFO::DEFAULT_CONTEXT); !text.empty())
        return text;
  return CGUIInfoLabel::GetLabel("$INFO[System.CurrentWindow]", INFO::DEFAULT_CONTEXT);
}

const char* KeyOf(Op op)
{
  switch (op)
  {
    case Op::UP:
      return "up";
    case Op::DOWN:
      return "down";
    case Op::LEFT:
      return "left";
    case Op::RIGHT:
      return "right";
    case Op::OK:
      return "select";
    case Op::BACK:
      return "back";
    case Op::OPTIONS:
      return "menu";
    case Op::INFO:
      return "info";
    default:
      return nullptr;
  }
}
} // namespace

CHadesWeb& CHadesWeb::Get()
{
  static CHadesWeb web;
  return web;
}

int64_t CHadesWeb::Clock()
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

bool CHadesWeb::Unit(const char* name, bool start)
{
  CDBusMessage message("org.freedesktop.systemd1", "/org/freedesktop/systemd1", "org.freedesktop.systemd1.Manager",
                       start ? "StartUnit" : "StopUnit");
  message.AppendArguments(name, "replace");
  CDBusError error;
  if (message.SendSystem(error))
    return true;
  error.Log("Hades in the browser: systemd does not answer");
  return false;
}

bool CHadesWeb::Start(bool byHand)
{
  if (Running())
    return true;
  const passwd* user = getpwnam(PORTER);
  if (!user)
  {
    CLog::Log(LOGERROR, "Hades in the browser: this system has no {}", PORTER);
    return false;
  }
  const std::string phones = ReadPhones();
  {
    const std::lock_guard lock(m_mutex);
    m_phones = phones;
    m_meeting = {};
  }
  const int64_t after = !byHand && access(FAILED, F_OK) == 0 ? AFTER_FAILING_MS : 0;
  if (!m_service.Start({KODI_SOCKET, user->pw_uid, user->pw_gid, -1, after}, phones))
    return false;
  MakeFolder();
  if (const int mark = open(Mark().c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600); mark >= 0)
    close(mark);
  if (!Unit(UNIT, true))
  {
    m_service.Stop();
    return false;
  }
  m_watching = Player()->IsPlaying() ? Time() : 0;
  CServiceBroker::GetAnnouncementManager()->AddAnnouncer(this, ANNOUNCEMENT::Player);
  PARTS::StartMoments();
  CLog::Log(LOGINFO, "Hades in the browser: on, at {}", Address());
  return true;
}

void CHadesWeb::Stop()
{
  if (!Running())
    return;
  CServiceBroker::GetAnnouncementManager()->RemoveAnnouncer(this);
  m_service.Stop();
  // (and nothing of what the phones had asked for stays: no notice, no timer, nothing measured)
  PARTS::StopMoments();
  PARTS::StopCalibration();
  PARTS::StopPc();
  PARTS::StopRoom();
  PARTS::StopSpeakers();
  PARTS::StopPicture();
  PARTS::StopLibrary();
  PARTS::StopFilm();
  PARTS::StopSettings();
  PARTS::StopScreen();
  const std::lock_guard lock(m_mutex);
  m_meeting.stage = Meeting::Stage::CLOSED;
  ++m_meeting.serial;
}

void CHadesWeb::TurnOff()
{
  // (first the port: nobody comes to a door with nobody behind it. Also where it should be closed already: systemd, asked
  // to start Kodi again while it was closing it, leaves it as it was)
  const bool was = unlink(Mark().c_str()) == 0;
  Unit(UNIT, false);
  Stop();
  if (was)
    CLog::Log(LOGINFO, "Hades in the browser: off");
}

/*!
 * \brief The porter finds Kodi from now on. Who answered meanwhile goes, and the phones that it had come here
 */
void CHadesWeb::AtTheDoor()
{
  Unit(RESCUE, false);
}

// ---------------------------------------------------------------------------------------------- addresses and names

std::string CHadesWeb::Address()
{
  const CNetworkInterface* card = CServiceBroker::GetNetwork().GetFirstConnectedInterface();
  const std::string address = card ? card->GetCurrentIPAddress() : "";
  return address.empty() ? "" : StringUtils::Format("http://{}:{}", address, PORT);
}

std::string CHadesWeb::AddressByName()
{
  std::string name;
  if (!CServiceBroker::GetNetwork().GetHostName(name) || name.empty())
    return "";
  StringUtils::ToLower(name);
  return StringUtils::Format("http://{}.local:{}", name, PORT);
}

std::string CHadesWeb::LevelName(Level level)
{
  switch (level)
  {
    case Level::RESCUE:
      return Text(67010);
    case Level::GUEST:
      return Text(66312);
    case Level::REMOTE:
      return Text(66313);
    case Level::PICTURE:
      return Text(66314);
    case Level::ADMINISTER:
      break;
  }
  return Text(66315);
}

bool CHadesWeb::MaySetUp()
{
  if (CInputLevel::MaySetUp())
    return true;
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, Text(66300), Text(66340));
  return false;
}

// ---------------------------------------------------------------------------------------------- letting a phone in

void CHadesWeb::OpenWindow()
{
  const std::string address = Address();
  // (somebody at the TV sees Kodi: it does answer)
  m_service.Come();
  {
    const std::lock_guard lock(m_mutex);
    m_meeting.stage = Meeting::Stage::CLOSED;
    ++m_meeting.serial;
  }
  m_service.Run(
      [this, address](CChannel& channel, int64_t now)
      {
        const auto secret = channel.OpenWindow(now);
        const std::lock_guard lock(m_mutex);
        m_meeting = {secret ? Meeting::Stage::CODE : Meeting::Stage::GONE, "", Clock() + channel.WindowLeft(now), {},
                     Level::GUEST, m_meeting.serial + 1};
        if (!secret)
          return;
        // (behind the #, which a browser does not send; base64 without what a link would change)
        constexpr std::string_view LETTERS = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
        std::string code;
        uint32_t bits = 0;
        int count = 0;
        for (const uint8_t b : *secret)
        {
          bits = bits << 8 | b;
          for (count += 8; count >= 6; count -= 6)
            code += LETTERS[bits >> (count - 6) & 63];
        }
        code += LETTERS[bits << (6 - count) & 63];
        m_meeting.link = address.empty() ? "" : address + "/#" + code;
      });
}

void CHadesWeb::CloseWindow()
{
  m_service.Run([](CChannel& channel, int64_t) { channel.CloseWindow(); });
  const std::lock_guard lock(m_mutex);
  m_meeting.stage = Meeting::Stage::CLOSED;
  m_meeting.link.clear();
  ++m_meeting.serial;
}

void CHadesWeb::Answer(std::optional<Level> level)
{
  uint64_t serial = 0;
  {
    const std::lock_guard lock(m_mutex);
    if (m_meeting.stage != Meeting::Stage::ASKS)
      return;
    serial = m_meeting.who.serial;
  }
  m_service.Run(
      [this, serial, level](CChannel& channel, int64_t)
      {
        const bool in = channel.Answer(serial, level);
        const std::lock_guard lock(m_mutex);
        if (m_meeting.stage != Meeting::Stage::ASKS || m_meeting.who.serial != serial)
          return;
        m_meeting.stage = !level ? Meeting::Stage::CLOSED : in ? Meeting::Stage::IN : Meeting::Stage::GONE;
        m_meeting.level = level.value_or(Level::GUEST);
        ++m_meeting.serial;
      });
}

CHadesWeb::Meeting CHadesWeb::Now() const
{
  const std::lock_guard lock(m_mutex);
  return m_meeting;
}

void CHadesWeb::Ask(const Candidate& candidate)
{
  const std::lock_guard lock(m_mutex);
  m_meeting.stage = Meeting::Stage::ASKS;
  m_meeting.who = candidate;
  m_meeting.link.clear();
  m_meeting.until = Clock() + CChannel::WINDOW_MS;
  ++m_meeting.serial;
}

void CHadesWeb::CandidateGone()
{
  const std::lock_guard lock(m_mutex);
  m_meeting.stage = Meeting::Stage::GONE;
  ++m_meeting.serial;
}

void CHadesWeb::Settle()
{
  if (!Running())
    return;
  // (the service saves the phones after what it was asked in one turn: the second is of the next one. It takes less than a
  // millisecond; no longer than this, if it is being turned off)
  auto done = std::make_shared<CEvent>();
  m_service.Run([this, done](CChannel&, int64_t) { m_service.Run([done](CChannel&, int64_t) { done->Set(); }); });
  done->Wait(std::chrono::milliseconds(500));
}

CPhones CHadesWeb::Saved() const
{
  std::string text;
  {
    const std::lock_guard lock(m_mutex);
    text = m_phones;
  }
  CPhones phones;
  phones.Read(Running() ? text : ReadPhones());
  return phones;
}

std::vector<Phone> CHadesWeb::Phones() const
{
  return Saved().All();
}

std::vector<HADESWEB::ActionKey> CHadesWeb::Keys() const
{
  return Saved().Keys();
}

void CHadesWeb::AddKey(const HADESWEB::ActionKey& key)
{
  m_service.Run([key](CChannel& channel, int64_t) { channel.AddKey(key); });
}

void CHadesWeb::RemoveKey(const std::string& id)
{
  m_service.Run([id](CChannel& channel, int64_t) { channel.RemoveKey(id); });
  m_service.Come();
}

void CHadesWeb::Remove(const PhoneId& id)
{
  // (one that is put out is out everywhere: who answers while Kodi does not has them as they were, and goes after they are
  // saved)
  m_service.Run([id](CChannel& channel, int64_t) { channel.Remove(id); });
  m_service.Come();
}

void CHadesWeb::SetLevel(const PhoneId& id, Level level)
{
  m_service.Run([id, level](CChannel& channel, int64_t) { channel.SetLevel(id, level); });
  m_service.Come();
}

void CHadesWeb::Rename(const PhoneId& id, const std::string& name)
{
  m_service.Run([id, name](CChannel& channel, int64_t) { channel.SetName(id, name); });
}

// ---------------------------------------------------------------------------------------------- for the service

void CHadesWeb::Save(const std::string& phones)
{
  {
    const std::lock_guard lock(m_mutex);
    m_phones = phones;
  }
  if (!WritePhones(phones))
    CLog::Log(LOGERROR, "Hades in the browser: the phones that were let in could not be saved in {}", Folder());
}

int64_t CHadesWeb::Time()
{
  return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

void CHadesWeb::Announce(ANNOUNCEMENT::AnnouncementFlag flag,
                         const std::string& sender,
                         const std::string& message,
                         const CVariant& data)
{
  // (a permission does not end in the middle of a film: HADESWEB::HasEnded())
  if (message == "OnStop")
  {
    m_watching = 0;
    OnApplication(PARTS::FilmEnds);
  }
  else if ((message == "OnPlay" || message == "OnResume") && !m_watching)
  {
    m_watching = Time();
    OnApplication(PARTS::FilmBegins);
  }
}

void CHadesWeb::Log(const std::string& line)
{
  CLog::Log(LOGWARNING, "Hades in the browser: {}", line);
}

void CHadesWeb::Carry(uint64_t ticket, Level level, const Order& order)
{
  // (here, and not on the application thread: it is for a Kodi that does not move either)
  if (order.op == Op::RESTART_KODI || order.op == Op::START_CLEAN)
  {
    // Who may restart the PC may restart Kodi while it answers, as in the menu of the TV; the others, once it does not
    if (!May(level, Op::RESTART))
      return Done(ticket, Result::LEVEL);
    CLog::Log(LOGINFO, "Hades in the browser: {} asked for from a phone",
              order.op == Op::RESTART_KODI ? "Kodi started again," : order.number ? "a start with everything as it comes," : "the way back from it,");
    const bool clean = order.op == Op::START_CLEAN && order.number;
    return Done(ticket, HELPER::Do(clean ? HELPER::CLEAN : HELPER::RESTART_KODI) ? Result::DONE : Result::NOTHING);
  }
  // (it waits for a picture, and it comes many times a second: neither is for the thread that draws the film. Who may ask
  // for it was seen already, and no window counts for it: Check())
  if (order.op == Op::LIVE)
    return PARTS::Live(LiveAsk(order.number), PARTS::CAnswer([this, ticket](Result result, Bytes&& given, CChannel::What what)
                                                             { Done(ticket, result, std::move(given), what); }));
  OnApplication([this, ticket, level, order] { Perform(ticket, level, order); });
}

void CHadesWeb::Look()
{
  OnApplication([this] { Gather(); });
}

void CHadesWeb::Done(uint64_t ticket, Result result, Bytes&& given, CChannel::What what)
{
  m_service.Run([ticket, result, what, given = std::move(given)](CChannel& channel, int64_t) mutable
                { channel.Done(ticket, result, std::move(given), what); });
}

// ---------------------------------------------------------------------------------------------- orders

/*!
 * \brief The TV says that a phone was let in until somebody closes it. Nobody has to go back to the remote control for
 *        that: whoever gives an order from a phone has seen it, and the order is for what is behind.
 */
void CHadesWeb::PutAwayNotice()
{
  if (Now().stage != Meeting::Stage::IN)
    return;
  if (auto* window = CServiceBroker::GetGUI()->GetWindowManager().GetWindow(WINDOW_DIALOG_HADES_PHONE))
    window->Close(true);
}

void CHadesWeb::Perform(uint64_t ticket, Level level, const Order& order)
{
  auto* gui = CServiceBroker::GetGUI();
  const auto player = Player();
  if (!gui || !player || !Running())
    return Done(ticket, Result::BUSY);
  if (May(level, order.op) && !OnlyLooks(order.op))
    PutAwayNotice();
  const std::vector<InFront> front = InFrontNow();
  const Result allowed = Check(level, order.op, {front, CInputLevel::SystemAsks(), AsksForText(), CInputLevel::TvAsks()});
  if (allowed != Result::DONE)
    return Done(ticket, allowed);
  const PARTS::CAnswer answer([this, ticket](Result result, Bytes&& given, CChannel::What what)
                              { Done(ticket, result, std::move(given), what); });
  if (order.op == Op::COVER)
    return player->IsPlaying() ? PARTS::GiveCover(g_application.CurrentFileItem(), answer) : answer(Result::NOTHING);

  const auto power = CServiceBroker::GetAppComponents().GetComponent<CApplicationPowerHandling>();
  if (!OnlyLooks(order.op))
  {
    power->ResetSystemIdleTimer();
    if (!KeyOf(order.op))
    {
      // (what the TV asks because of it is of this phone: an action of a remote control says so by itself)
      CInputLevel::Next(level);
      CInputLevel::Taken();
    }
  }
  // (what is asked of a part is not a key of a remote control: nothing on the TV has to be awake for it)
  switch (order.op)
  {
    case Op::SETTINGS:
    case Op::SETTING_TO:
    case Op::SETTING_NORMAL:
    case Op::SETTINGS_NORMAL:
    case Op::SETTING_KEEP:
    case Op::SETTINGS_FIND:
      return PARTS::Settings(order, answer);
    case Op::PICTURE_SAFE:
      return PARTS::Screen(order, answer);
    case Op::CHANGE_STEP:
      return PARTS::Step(order.number, answer);
    default:
      break;
  }
  const auto in = [op = static_cast<int>(order.op)](Op first, Op last)
  { return op >= static_cast<int>(first) && op <= static_cast<int>(last); };
  if (in(Op::AUDIO_TRACK, Op::RESTART))
    return PARTS::Film(order, answer);
  if (in(Op::ROWS, Op::CARD_ART) || order.op == Op::QUEUE_MOVE)
    return PARTS::Library(order, answer);
  if (in(Op::METERS, Op::PAST) || order.op == Op::PROFILE_PUT)
    return PARTS::Picture(order, answer);
  if (order.op == Op::SPEAKER || order.op == Op::SPEAKERS_PUT || order.op == Op::SPEAKERS_DO)
    return PARTS::Speakers(order, answer);
  if (in(Op::ROOM, Op::ROOM_DO))
    return PARTS::Room(order, answer);
  if (in(Op::EQUALIZER, Op::EQUALIZER_OWN))
    return PARTS::Sound(order, answer);
  if (in(Op::PC, Op::UPDATE))
    return PARTS::Pc(order, answer);
  if (in(Op::KEYS, Op::KEY_OUT))
    return PARTS::Pc(order, answer);
  if (in(Op::SCREEN, Op::SCREEN_SEEN))
    return PARTS::Screen(order, answer);
  if (in(Op::PROJECTOR, Op::PROJECTOR_KIND))
    return PARTS::Projector(order, answer);
  if (in(Op::CALIBRATION, Op::CALIBRATION_OUT) || order.op == Op::CALIBRATION_HALF)
    return PARTS::Calibration(order, answer);
  if (order.op == Op::TRY_MANY)
    return PARTS::Picture(order, answer);
  if (in(Op::HAND, Op::HAND_LINES))
    return PARTS::Hand(order, answer);
  if (in(Op::METER, Op::METER_REPORT))
    return PARTS::Meter(order, answer);
  if (in(Op::MOMENTS, Op::MOMENT_OUT))
    return PARTS::Moments(order, answer);
  const char* key = KeyOf(order.op);
  if (key || order.op == Op::HOME)
  {
    // (as with any remote control, the first press only wakes the screen)
    power->ResetScreenSaver();
    if (power->WakeUpScreenSaverAndDPMS())
      return Done(ticket, Result::DONE);
  }

  // The phone is answered before: what an order opens may not return until it is closed.
  const bool plays = player->IsPlaying();
  const auto act = [&](bool can, const CAction& action)
  {
    Done(ticket, can ? Result::DONE : Result::NOTHING);
    if (can)
      Act(level, action);
  };
  switch (order.op)
  {
    case Op::HOME:
      Done(ticket, Result::DONE);
      gui->GetWindowManager().ActivateWindow(WINDOW_HOME);
      return;
    case Op::PLAY_PAUSE:
    case Op::PAUSE_TO:
    {
      if (!plays || (order.op == Op::PLAY_PAUSE && !order.number))
        return act(plays, CAction(ACTION_PLAYER_PLAYPAUSE));
      // A page, and a key for home automation, ask for one of the two: where it is so already there is nothing to do. What
      // goes fast forward is not paused, nor playing: the one action for both would only bring it back to its speed
      const bool pause = order.number == (order.op == Op::PAUSE_TO ? 1 : HADESWEB::ONLY_PAUSE), paused = player->IsPaused();
      if (pause ? paused : !paused && player->GetPlaySpeed() == 1.0f)
        return Done(ticket, Result::DONE);
      return act(true, CAction(pause ? ACTION_PAUSE : ACTION_PLAYER_PLAY));
    }
    case Op::STOP:
      return act(plays, CAction(ACTION_STOP));
    case Op::CHAPTER:
      return act(plays && player->GetChapterCount() > 0,
                 CAction(order.number < 0 ? ACTION_CHAPTER_OR_BIG_STEP_BACK : ACTION_CHAPTER_OR_BIG_STEP_FORWARD));
    case Op::SEEK_BY:
    case Op::SEEK_TO:
    {
      const bool can = plays && player->CanSeek();
      Done(ticket, can ? Result::DONE : Result::NOTHING);
      if (can && order.op == Op::SEEK_BY)
        player->GetSeekHandler().SeekSeconds(order.number);
      else if (can)
        player->SeekTime(std::min<int64_t>(order.number * int64_t{1000}, player->GetTotalTime()));
      return;
    }
    case Op::VOLUME_BY:
    case Op::VOLUME_TO:
      return Done(ticket, Volume(order));
    case Op::MUTE:
      // (nor can sound that goes out as it is in the file be made silent here)
      return !Receiver() && Player()->IsPassthrough() ? Done(ticket, Result::NOTHING)
                                                      : act(true, CAction(ACTION_MUTE));
    case Op::TYPED:
    case Op::TEXT_DONE:
      return Done(ticket, Write(order));
    default:
      return act(key != nullptr, OfKey(key ? key : ""));
  }
}

Result CHadesWeb::Volume(const Order& order)
{
  if (const auto receiver = Receiver())
  {
    // it goes in steps of its own, that nobody knows how loud they are: a few at a time
    if (order.op != Op::VOLUME_BY)
      return Result::NOTHING;
    for (int i = 0; i < std::min(std::abs(order.number), 3); ++i)
      order.number > 0 ? receiver->VolumeUp() : receiver->VolumeDown();
    return Result::DONE;
  }
  // (sound that goes out as it is in the file has the volume of what plays it)
  if (Player()->IsPassthrough())
    return Result::NOTHING;
  const auto volume = CServiceBroker::GetAppComponents().GetComponent<CApplicationVolumeHandling>();
  const double now = volume->GetVolumePercent();
  const double to = m_volume.Allow(Clock(), now, order.op == Op::VOLUME_TO ? order.number : now + order.number);
  if (volume->IsMuted() && to >= now)
    volume->ToggleMute();
  volume->SetVolume(static_cast<float>(to));
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_VOLUME_SHOW, to < now ? ACTION_VOLUME_DOWN : ACTION_VOLUME_UP);
  return Result::DONE;
}

Result CHadesWeb::Write(const Order& order)
{
  const bool whole = order.op == Op::TEXT_DONE;
  if (CGUIKeyboardFactory::isKeyboardActivated())
    return CGUIKeyboardFactory::SendTextToActiveKeyboard(order.text, whole) ? Result::DONE : Result::NOTHING;
  CGUIDialogNumeric* numeric = Numeric();
  if (!numeric)
    return Result::NOTHING;
  // the dialog for a number has its own keys: those that make what the phone had written into what it has now
  std::string digits;
  std::ranges::copy_if(order.text, std::back_inserter(digits), [](char c) { return c >= '0' && c <= '9'; });
  size_t same = 0;
  while (same < digits.size() && same < m_typed.size() && digits[same] == m_typed[same])
    ++same;
  for (size_t i = m_typed.size(); i > same; --i)
    numeric->OnAction(CAction(ACTION_BACKSPACE));
  for (size_t i = same; i < digits.size(); ++i)
    numeric->OnAction(CAction(REMOTE_0 + (digits[i] - '0')));
  m_typed = digits;
  if (whole)
    numeric->OnAction(CAction(ACTION_ENTER));
  return Result::DONE;
}

// ---------------------------------------------------------------------------------------------- what the phones are told

void CHadesWeb::Gather()
{
  auto* gui = CServiceBroker::GetGUI();
  const auto player = Player();
  const auto settings = CServiceBroker::GetSettingsComponent();
  if (!gui || !player || !settings || !Running())
    return m_service.Looked([](CChannel&, int64_t) {});
  const int64_t clock = Clock();
  struct Section
  {
    std::string name;
    Level least;
    std::string json;
    std::optional<std::pair<Level, std::string>> more{};
  };
  std::vector<Section> sections;

  // what plays
  CVariant now(CVariant::VariantTypeObject);
  const bool plays = player->IsPlaying();
  now["s"] = !plays ? "none" : player->IsPaused() ? "pause" : "play";
  if (plays)
  {
    const CFileItem& item = g_application.CurrentFileItem();
    std::string title, more;
    if (item.HasPVRChannelInfoTag())
    {
      title = CGUIInfoLabel::GetLabel("$INFO[VideoPlayer.Title]$INFO[MusicPlayer.Title]", INFO::DEFAULT_CONTEXT);
      more = item.GetPVRChannelInfoTag()->ChannelName();
    }
    else if (item.HasVideoInfoTag())
    {
      const CVideoInfoTag& tag = *item.GetVideoInfoTag();
      title = tag.m_strTitle;
      if (!tag.m_strShowTitle.empty())
      {
        more = tag.m_strShowTitle;
        if (tag.m_iSeason >= 0 && tag.m_iEpisode >= 0)
          more += StringUtils::Format(" · {}x{:02}", tag.m_iSeason, tag.m_iEpisode);
      }
      else if (tag.HasYear())
        more = std::to_string(tag.GetYear());
      if (!tag.m_strPlot.empty() || !tag.m_strPlotOutline.empty())
        now["about"] = true;
    }
    else if (item.HasMusicInfoTag())
    {
      title = item.GetMusicInfoTag()->GetTitle();
      more = item.GetMusicInfoTag()->GetArtistString();
    }
    now["title"] = title.empty() ? PARTS::LabelOf(item) : title;
    now["more"] = more;
    now["kind"] = player->HasGame() ? "game" : player->HasVideo() ? "video" : "music";
    // The time is told once, with when it was and how fast it goes, and again only when it is not what comes of that
    const int64_t time = player->GetTime();
    const float speed = player->IsPaused() ? 0.0f : player->GetPlaySpeed();
    const int64_t expected = m_toldTime + static_cast<int64_t>(static_cast<float>(clock - m_toldAt) * m_toldSpeed);
    const std::string what = item.GetPath();
    if (what != m_toldWhat || speed != m_toldSpeed || std::abs(expected - time) > TIME_MAY_DIFFER)
    {
      m_toldWhat = what;
      m_toldTime = time;
      m_toldAt = clock;
      m_toldSpeed = speed;
    }
    now["t"] = m_toldTime;
    now["at"] = m_toldAt;
    now["speed"] = static_cast<double>(m_toldSpeed);
    now["d"] = player->GetTotalTime();
    now["seek"] = player->CanSeek();
    if (const int chapters = player->GetChapterCount(); chapters > 1)
    {
      now["chapters"] = chapters;
      now["chapter"] = player->GetChapter();
    }
    if (const std::string cover = PARTS::CoverName(item); !cover.empty())
      now["cover"] = cover;
  }
  sections.emplace_back("now", Level::GUEST, JsonToTell(now));

  // ... and its chapters, for the bar of its time: where each one begins, in seconds, and its name
  const int chapters = plays ? player->GetChapterCount() : 0;
  if (const std::string of = std::to_string(chapters) + (chapters ? m_toldWhat : ""); of != m_marksOf)
  {
    m_marksOf = of;
    CVariant marks(CVariant::VariantTypeArray);
    for (int i = 1; chapters > 1 && i <= std::min(chapters, MOST_CHAPTERS); ++i)
    {
      std::string name;
      player->GetChapterName(name, i);
      CVariant mark(CVariant::VariantTypeArray);
      mark.push_back(player->GetChapterPos(i));
      mark.push_back(HADESWEB::CleanName(name));
      marks.push_back(std::move(mark));
    }
    m_marks = JsonToTell(marks);
  }
  sections.emplace_back("marks", Level::GUEST, m_marks);

  // what the TV is sent: what the player information says of it
  CVariant out(CVariant::VariantTypeObject);
  if (const CGUIWindow* home = plays ? gui->GetWindowManager().GetWindow(WINDOW_HOME) : nullptr)
  {
    using namespace KODI::UTILS::PLAYBACK_SUMMARY;
    const auto add = [&](const char* name, const std::string& key)
    {
      if (const std::string value = home->GetProperty(key).asString(); !value.empty())
        out[name] = value;
    };
    add("state", STATE_PROPERTY);
    add("video", "hades.sum.vbadge");
    add("size", "hades.video.size");
    add("mode", "hades.out.mode");
    add("signal", "hades.out.signal");
    add("depth", "hades.out.depth");
    add("audio", "hades.sum.abadge");
    add("path", "hades.audio.path");
    add("channels", "hades.audio.channels");
    add("rate", "hades.audio.rate");
  }
  sections.emplace_back("out", Level::GUEST, JsonToTell(out));

  // the volume
  const auto volume = CServiceBroker::GetAppComponents().GetComponent<CApplicationVolumeHandling>();
  const bool receiver = Receiver() != nullptr;
  CVariant sound(CVariant::VariantTypeObject);
  const bool theirs = !receiver && player->IsPassthrough();
  sound["form"] = receiver ? "steps" : theirs ? "theirs" : "level";
  sound["muted"] = (volume->IsMuted() && !theirs) || CServiceBroker::GetPeripherals().IsMuted();
  if (!receiver)
    sound["level"] = static_cast<int>(volume->GetVolumePercent() + 0.5f);
  sections.emplace_back("vol", Level::GUEST, JsonToTell(sound));

  // what has the focus, and what a phone needs to use it
  const std::vector<InFront> front = InFrontNow();
  const HADESWEB::Front asks{front, CInputLevel::SystemAsks(), AsksForText(), CInputLevel::TvAsks()};
  CVariant focus(CVariant::VariantTypeObject);
  focus["window"] = InWords(*gui);
  const int active = gui->GetWindowManager().GetActiveWindow() & WINDOW_ID_MASK;
  focus["full"] = gui->GetWindowManager().GetTopmostModalDialog() == WINDOW_INVALID && !player->IsInMenu() &&
                  (active == WINDOW_FULLSCREEN_VIDEO || active == WINDOW_FULLSCREEN_LIVETV || active == WINDOW_VISUALISATION);
  int needs = static_cast<int>(Level::REMOTE);
  while (needs < static_cast<int>(Level::ADMINISTER) && Check(static_cast<Level>(needs), Op::OK, asks) != Result::DONE)
    ++needs;
  focus["needs"] = needs;
  focus["question"] = Check(Level::ADMINISTER, Op::OK, asks) == Result::QUESTION;
  // (what the control says can be a name, an address or a value of a window that the phone may not use: only that there is
  // such a window is told to it)
  const std::string without = JsonToTell(focus);
  focus["text"] = CGUIInfoLabel::GetLabel("$INFO[System.CurrentControl]", INFO::DEFAULT_CONTEXT);
  sections.push_back({"focus", Level::REMOTE, without, std::pair(static_cast<Level>(needs), JsonToTell(focus))});

  // a text that the TV asks for: what is there already goes too, unless it is a password
  CVariant ask(CVariant::VariantTypeNull);
  const bool keyboard = CGUIKeyboardFactory::isKeyboardActivated();
  const CGUIDialogNumeric* numeric = keyboard ? nullptr : Numeric();
  if (keyboard || numeric)
  {
    if (!m_asked)
    {
      ++m_askedSerial;
      m_typed.clear();
    }
    const auto* generic = gui->GetWindowManager().GetWindow<CGUIDialogKeyboardGeneric>(WINDOW_DIALOG_KEYBOARD);
    const bool shown = keyboard && generic && gui->GetWindowManager().IsWindowActive(WINDOW_DIALOG_KEYBOARD);
    // (one that is not known counts as a password)
    const bool hidden = numeric ? numeric->IsInputHidden() : !shown || generic->IsInputHidden();
    ask = CVariant(CVariant::VariantTypeObject);
    ask["id"] = m_askedSerial;
    ask["kind"] = numeric ? (hidden ? "code" : "number") : hidden ? "password" : "text";
    ask["head"] = CGUIInfoLabel::GetLabel(numeric ? "$INFO[Control.GetLabel(1)]" : "$INFO[Control.GetLabel(311)]",
                                          numeric ? WINDOW_DIALOG_NUMERIC : WINDOW_DIALOG_KEYBOARD);
    if (shown && !hidden)
      ask["text"] = generic->GetText();
  }
  m_asked = keyboard || numeric;
  // (who may not write there is not told what it is about either)
  sections.emplace_back("ask", static_cast<Level>(needs), JsonToTell(ask));

  CVariant tv(CVariant::VariantTypeObject);
  tv["name"] = settings->GetSettings()->GetString(CSettings::SETTING_SERVICES_DEVICENAME);
  sections.emplace_back("tv", Level::GUEST, JsonToTell(tv));

  // ... and what each part has to say
  const PARTS::Tell tell = [&sections](const char* name, Level least, const CVariant& what)
  { sections.emplace_back(name, least, JsonToTell(what)); };
  PARTS::TellFilm(tell);
  PARTS::TellLibrary(tell);
  PARTS::TellSettings(tell);
  PARTS::TellPicture(tell);
  PARTS::TellSound(tell);
  PARTS::TellRoom(tell);
  PARTS::TellSpeakers(tell);
  PARTS::TellPc(tell);
  PARTS::TellMoments(tell);
  PARTS::TellProjector(tell);
  PARTS::TellCalibration(tell);
  PARTS::TellMeter(tell);
  PARTS::TellScreen(tell);

  m_service.Looked(
      [sections = std::move(sections)](CChannel& channel, int64_t)
      {
        for (const auto& [name, least, json, more] : sections)
          channel.Tell(name, least, json, more);
      });
}
