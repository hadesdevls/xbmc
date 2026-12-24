/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DRMDisplayWatch.h"

#include "DRMMonitorConfirm.h"
#include "DRMUtils.h"
#include "ServiceBroker.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPowerHandling.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogYesNo.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/helpers/DialogHelper.h"
#include "music/MusicLibraryQueue.h"
#include "pvr/PVRManager.h"
#include "pvr/guilib/PVRGUIActionsPowerManagement.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "video/VideoLibraryQueue.h"

#include <algorithm>
#include <chrono>
#include <errno.h>
#include <exception>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <mutex>
#include <string.h>
#include <utility>

#include <fcntl.h>
#include <libudev.h>
#include <poll.h>
#include <unistd.h>

using namespace KODI::WINDOWING::GBM;
using namespace std::chrono_literals;

namespace
{
// A display that is plugged in or turned on is announced several times while its driver reads
// it: the outputs are looked at once it has been quiet for this long.
constexpr auto SETTLE_TIME = 3s;
// The outputs are not asked before this long after a video was last set up, played or ended
// (the end of Dolby Vision turns the output off and on).
constexpr auto AFTER_VIDEO_TIME = 10s;
// When nothing can be asked now (the interface is not up yet, a dialog is open)
constexpr auto RETRY_TIME = 2s;
// How long after Kodi has started the displays that it does not use are waited for to be
// turned off (CDRMUtils::OtherDevicesPending()) before a look is taken all the same
constexpr auto START_TIME = 60s;
// How long the user has to answer the question, and what an answer that nobody could have
// given comes sooner than
constexpr unsigned int ASK_SECONDS = 20;
constexpr auto TOO_SOON_TIME = 700ms;
// A question that comes back this long after its time sat under another dialog: nobody is
// taken to have left it unanswered
constexpr auto LATE_TIME = 10s;
// How often the question is shown without anything coming of it, and how long after an offer
// of which nothing came the next one is made: each time twice as long, up to the second
constexpr int ASK_TRIES = 3;
constexpr std::chrono::seconds ASK_AGAIN_TIME = 30s;
constexpr std::chrono::seconds ASK_AGAIN_MAX_TIME = 120s;
// How often in a row the outputs may fail to be looked at before the event that asked for the
// look is given up, and the longest that is waited between two of those looks
constexpr unsigned int LOOK_TRIES = 6;
// How often Kodi is started again without anyone having said so, in one run of the system (the
// file is in memory and goes when the system stops), and never twice for one output
constexpr std::size_t UNASKED_MOVES = 2;
constexpr const char* MOVES_FILE = "/run/hades-display-moves";
// How many outputs the notice names
constexpr std::size_t NOTICE_NAMES = 4;

// What the application thread is asked, and what it answers (never less than 0)
enum : int
{
  STATE_UP = 1, //!< the interface is there to show something
  STATE_PLAYING = 2, //!< something plays, a video or not
  STATE_VIDEO = 4,
  //! a dialog is open that waits for the user (also the one of a stream that is being opened)
  STATE_MODAL = 8,
  STATE_STOPPING = 16,
  STATE_DARK = 32, //!< Kodi does not draw: it has put its display to sleep
  //! Kodi does what it would not turn the system off under: a library is being updated, a
  //! recording runs or is about to (CApplicationPowerHandling::CheckShutdown())
  STATE_BUSY = 64,
};

enum : int
{
  ANSWER_NOT_PUT, //!< the question could not be put now: nothing was shown
  ANSWER_DARK, //!< the same, because Kodi does not draw; it does not move by itself either
  ANSWER_NONE, //!< the question was shown, and what came back was not an answer to it
  ANSWER_LATER, //!< nobody answered, and Kodi does not move by itself now
  ANSWER_SPENT, //!< nobody answered, and Kodi was started again unasked often enough already
  ANSWER_STAY,
  ANSWER_STOPPING, //!< Kodi is stopping: nothing was answered, and nothing is to be done
  ANSWER_MOVED, //!< the user said to move: Kodi is being started again
  ANSWER_MOVED_UNASKED, //!< nobody answered: Kodi is being started again
  ANSWER_MOVED_UNSEEN, //!< nobody could be asked (Kodi does not draw): the same
  NOTICE_LATER,
  NOTICE_DONE,
};

// What became of an offer (CDRMDisplayWatch::Offer())
enum : int
{
  OFFER_SETTLED, //!< Kodi stays, and the display is not offered again as it is
  OFFER_LATER, //!< nothing came of it: it is made again, when the display is still there then
  OFFER_MOVED, //!< Kodi is being started again
};

// Something for the application thread to do. It is posted and never waited for: the result is
// looked for (CDRMDisplayWatch::CallApp()). It keeps itself until it has been done, so that it
// is there whatever has become of the watch by then; one that is still in the queue when Kodi
// stops is never done, and stays behind.
struct AppCall
{
  enum : int
  {
    PENDING = -1,
    RUNNING = -2,
    DROPPED = -3,
  };

  std::function<int()> work;
  std::atomic<int> result{PENDING};
  KODI::MESSAGING::ThreadMessageCallback message{};
  std::shared_ptr<AppCall> self;

  static void Run(void* data)
  {
    const std::shared_ptr<AppCall> call = std::move(static_cast<AppCall*>(data)->self);
    if (!call)
      return;

    // (the watch gives a call up that is not got to in time: it is not done late)
    int expected = PENDING;
    if (!call->result.compare_exchange_strong(expected, RUNNING))
      return;

    int result = 0;
    try
    {
      result = call->work();
    }
    catch (const std::exception& error)
    {
      CLog::LogF(LOGERROR, "{}", error.what());
    }
    call->result.store(result);
  }
};

// The functions from here to the end of this namespace run on the application thread.

int StateNow()
{
  if (g_application.IsStopping())
    return STATE_STOPPING;

  int state = 0;
  const auto gui = CServiceBroker::GetGUI();
  if (gui && gui->GetSkinInfo())
    state |= STATE_UP;
  if (gui && gui->GetWindowManager().HasModalDialog(true))
    state |= STATE_MODAL;

  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (player && player->IsPlaying())
    state |= STATE_PLAYING;
  if (player && player->IsPlayingVideo())
    state |= STATE_VIDEO;

  const auto power = CServiceBroker::GetAppComponents().GetComponent<CApplicationPowerHandling>();
  if (power && !power->GetRenderGUI())
    state |= STATE_DARK;

  if (CMusicLibraryQueue::GetInstance().IsRunning() ||
      CVideoLibraryQueue::GetInstance().IsRunning() ||
      !CServiceBroker::GetPVRManager().Get<PVR::GUI::PowerManagement>().CanSystemPowerdown(false))
    state |= STATE_BUSY;

  return state;
}

// Whether Kodi may be started again for this output without anyone having said so
bool CanMoveUnasked(const std::string& output)
{
  std::vector<std::string> made;
  std::ifstream file(MOVES_FILE);
  std::string line;
  while (std::getline(file, line))
  {
    if (!line.empty())
      made.emplace_back(line);
  }

  return made.size() < UNASKED_MOVES && std::ranges::find(made, output) == made.end();
}

// The same, and it is noted down when it may
bool SpendUnaskedMove(const std::string& output)
{
  if (!CanMoveUnasked(output))
    return false;

  std::ofstream file(MOVES_FILE, std::ios::app);
  file << output << '\n';
  file.flush();
  return file.good();
}

int PutNotice(const std::vector<std::string>& outputs)
{
  const int state = StateNow();
  if (state & STATE_STOPPING)
    return NOTICE_DONE;
  if (!(state & STATE_UP) || (state & STATE_DARK))
    return NOTICE_LATER;

  std::string names;
  for (std::size_t i = 0; i < outputs.size() && i < NOTICE_NAMES; ++i)
    names += (i > 0 ? ", " : "") + outputs[i];
  if (outputs.size() > NOTICE_NAMES)
    names += "...";

  std::string text = CGUIUtils::GetHadesString(39981, 31708);
  StringUtils::Replace(text, "{0}", names);
  CGUIDialogKaiToast::QueueNotification(
      CGUIDialogKaiToast::Info,
      CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(246), text, 12000);
  return NOTICE_DONE;
}

// The question. To move is the button that says yes, and the one that has the focus. Only
// what the user did is an answer (ReadAnswer(), DRMOutputChoice.h): a press of one of the two
// buttons, or going back. A dialog that was closed in any other way has "no" for its result
// too: by its own time running out (CGUIDialog::IsAutoClosed()), which is nobody answering, or
// by something that closes dialogs, which is no answer at all.
//
// The dialog is one for all of Kodi. Another caller can write its own question over one that
// is open, and the answer is then to that one; and the loop that waits for the dialog is left
// with the dialog open when Kodi stops drawing (its display was put to sleep). What comes back
// is taken for an answer only when the dialog was closed once since this put its question, and
// showed that question when it was (CGUIDialogBoxBase::GetClosed(): the dialog forgets its
// texts as it closes).
int PutQuestion(const std::string& output, const std::string& qualified)
{
  const int state = StateNow();
  if (state & STATE_STOPPING)
    return ANSWER_STOPPING;
  if (!(state & STATE_UP) || (state & (STATE_VIDEO | STATE_MODAL)))
    return ANSWER_NOT_PUT;

  // Kodi does not draw: a question would be seen by nobody. It is as with one that nobody
  // answers, at once.
  if (state & STATE_DARK)
  {
    if (!CanMoveUnasked(qualified))
      return ANSWER_DARK;
    if (state & (STATE_PLAYING | STATE_BUSY))
      return ANSWER_NOT_PUT;
    if (!SpendUnaskedMove(qualified))
      return ANSWER_DARK;

    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RESTARTAPP);
    return ANSWER_MOVED_UNSEEN;
  }

  // A question that is open in the dialog is not written over.
  auto* dialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogYesNo>(
      WINDOW_DIALOG_YES_NO);
  if (!dialog || dialog->IsDialogRunning())
    return ANSWER_NOT_PUT;

  // What no answer does is known before the question is put, and the question says it.
  const bool unasked = !(state & (STATE_PLAYING | STATE_BUSY)) && CanMoveUnasked(qualified);

  const std::string heading = CGUIUtils::GetHadesString(39985, 31704);
  std::string text = unasked ? CGUIUtils::GetHadesString(39984, 31705)
                             : CGUIUtils::GetHadesString(39980, 31709);
  StringUtils::Replace(text, "{0}", output);
  StringUtils::Replace(text, "{1}", std::to_string(ASK_SECONDS));

  // (so that IsAutoClosed() tells of this time: nothing else puts it back)
  dialog->Reset();
  std::string closedHeading;
  std::string closedText;
  const unsigned int closes = dialog->GetClosed(closedHeading, closedText);
  const auto start = std::chrono::steady_clock::now();
  const CGUIDialogYesNo::DialogResult result = CGUIDialogYesNo::ShowAndGetInput(
      CVariant{heading}, CVariant{text}, CVariant{CGUIUtils::GetHadesString(39982, 31707)},
      CVariant{CGUIUtils::GetHadesString(39983, 31706)}, CVariant{""}, ASK_SECONDS * 1000,
      CONTROL_YES_BUTTON);

  // Kodi may have been told to stop from within the question.
  if (g_application.IsStopping())
    return ANSWER_STOPPING;

  const auto gui = CServiceBroker::GetGUI();
  dialog = gui ? gui->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO)
               : nullptr;
  if (!dialog)
    return ANSWER_NONE;

  // Left open behind the loop that waited for it: nobody answered, and it would stay as a
  // question whose buttons do nothing.
  if (dialog->IsDialogRunning())
  {
    dialog->Close(true);
    return ANSWER_NONE;
  }

  const bool closedOnce = dialog->GetClosed(closedHeading, closedText) == closes + 1;
  const auto taken = std::chrono::steady_clock::now() - start;
  switch (ReadAnswer(closedOnce, closedHeading == heading && closedText == text,
                     taken < TOO_SOON_TIME, result == CGUIDialogYesNo::DIALOG_RESULT_YES,
                     result == CGUIDialogYesNo::DIALOG_RESULT_CANCEL || dialog->IsDeclined(),
                     dialog->IsAutoClosed()))
  {
    case DRMAnswer::NONE:
      return ANSWER_NONE;
    case DRMAnswer::STAY:
      return ANSWER_STAY;
    case DRMAnswer::MOVE:
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RESTARTAPP);
      return ANSWER_MOVED;
    case DRMAnswer::NOBODY:
      break;
  }

  // Nobody answered in all that time: the screen of the question may be one that nobody sees.
  // Kodi moves where the question said that it would, unless Kodi is busy by now, and not
  // without end. (A question that comes back long after its time ran out under another dialog,
  // which someone was busy with.)
  const bool busy =
      (StateNow() & (STATE_STOPPING | STATE_PLAYING | STATE_BUSY | STATE_MODAL)) != 0;
  switch (WhenNobodyAnswers(unasked, CanMoveUnasked(qualified), busy,
                            taken > std::chrono::seconds(ASK_SECONDS) + LATE_TIME))
  {
    case DRMUnasked::SPENT:
      return ANSWER_SPENT;
    case DRMUnasked::LATER:
      return ANSWER_LATER;
    case DRMUnasked::MOVE:
      break;
  }
  if (!SpendUnaskedMove(qualified))
    return ANSWER_SPENT;

  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RESTARTAPP);
  return ANSWER_MOVED_UNASKED;
}

// Kodi shows itself on no output: there is nobody to ask
int RestartUnasked(const std::string& qualified)
{
  const int state = StateNow();
  if (state & STATE_STOPPING)
    return ANSWER_STOPPING;
  if (state & (STATE_PLAYING | STATE_BUSY))
    return ANSWER_LATER;
  if (!SpendUnaskedMove(qualified))
    return ANSWER_SPENT;

  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RESTARTAPP);
  return ANSWER_MOVED_UNASKED;
}

std::string Connected(const DRMLook& look)
{
  std::string names;
  for (const auto& outputs : look.outputs)
  {
    for (const DRMOutput& output : outputs)
    {
      if (output.connected)
        names += (names.empty() ? "" : ", ") + QualifiedOutputName(output);
    }
  }
  return names.empty() ? "none" : names;
}

// ---- Hades: a monitor that only a start of Kodi could take (DRMMonitorConfirm.h)

namespace CONFIRM = MONITOR_CONFIRM;

// How long the question waits for an answer, and how long a start waits for the interface to be
// there to ask it (shown, no other dialog open) before the monitor counts as not kept
constexpr unsigned int KEEP_SECONDS = 15;
constexpr auto KEEP_WAIT_TIME = 90s;

enum : int
{
  KEEP_NOT_PUT, //!< the interface cannot show the question now
  KEEP_YES,
  KEEP_NO, //!< anything but yes
  KEEP_STOPPING,
};

// Where it is noted down: with the user's data, which outlasts Kodi and a start of the system (a
// display that shows nothing may well be followed by turning the machine off and on)
std::string MonitorFile()
{
  return CSpecialProtocol::TranslatePath("special://masterprofile/hades-monitor-confirm");
}

std::optional<CONFIRM::Pending> ReadMonitorPending(bool& present)
{
  std::ifstream file(MonitorFile());
  present = file.is_open();
  if (!present)
    return std::nullopt;
  std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  return CONFIRM::Parse(text);
}

// Written whole to the disk (synced), then put in place: a start finds the one before or this one
bool WriteMonitorPending(const CONFIRM::Pending& pending)
{
  const std::string path = MonitorFile();
  const std::string temp = path + ".new";
  const std::string text = CONFIRM::Serialize(pending);
  const int fd = open(temp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0)
    return false;
  bool written = write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
  written = fsync(fd) == 0 && written;
  written = close(fd) == 0 && written;
  if (!written || rename(temp.c_str(), path.c_str()) != 0)
  {
    unlink(temp.c_str());
    return false;
  }
  const std::string folder = path.substr(0, path.find_last_of('/'));
  if (const int dir = open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); dir >= 0)
  {
    fsync(dir);
    close(dir);
  }
  return true;
}

void RemoveMonitorPending()
{
  const std::string path = MonitorFile();
  if (unlink(path.c_str()) != 0 && errno != ENOENT)
    CLog::LogF(LOGWARNING, "Monitor: {} could not be removed: {}", path, strerror(errno));
}

// What the setting's value is shown as: Default in the language of the user
std::string MonitorLabel(const std::string& value)
{
  return value == CONFIRM::DEFAULT
             ? CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(571)
             : value;
}

// The functions from here to the end of this namespace run on the application thread.

int AskKeepMonitor(const std::string& shown, const std::string& otherwise)
{
  const int state = StateNow();
  if (state & STATE_STOPPING)
    return KEEP_STOPPING;
  if (!(state & STATE_UP) || (state & (STATE_MODAL | STATE_DARK)))
    return KEEP_NOT_PUT;

  std::string text = otherwise == CONFIRM::DEFAULT ? CGUIUtils::GetHadesString(39861, 31732)
                                                   : CGUIUtils::GetHadesString(39859, 31730);
  StringUtils::Replace(text, "{0}", shown);
  StringUtils::Replace(text, "{1}", MonitorLabel(otherwise));
  namespace HELPERS = KODI::MESSAGING::HELPERS;
  const std::string heading = CGUIUtils::GetHadesString(39858, 31729);
  const HELPERS::DialogResponse answer = HELPERS::ShowYesNoDialogText(
      CVariant{heading}, CVariant{text}, CVariant{}, CVariant{}, KEEP_SECONDS * 1000);
  if (g_application.IsStopping())
    return KEEP_STOPPING;
  return answer == HELPERS::DialogResponse::CHOICE_YES ? KEEP_YES : KEEP_NO;
}

// The setting is given a value of a decision, taken as it is (no move, no question), and saved;
// then what is noted down for the next start is written (or removed), and Kodi is started again
// where that is decided. In this order: a start finds what is noted down only with the setting
// that goes with it.
int SetMonitor(const std::string& value,
               const std::optional<CONFIRM::Pending>& next,
               bool restart,
               const std::string& notice)
{
  if (g_application.IsStopping())
    return KEEP_STOPPING;
  const auto settingsComponent = CServiceBroker::GetSettingsComponent();
  const auto settings = settingsComponent ? settingsComponent->GetSettings() : nullptr;
  if (!settings)
    return KEEP_NOT_PUT;

  CONFIRM::g_quiet = true;
  settings->SetString(CSettings::SETTING_VIDEOSCREEN_MONITOR, value);
  CONFIRM::g_quiet = false;
  settings->Save();
  if (!next)
    RemoveMonitorPending();
  else if (!WriteMonitorPending(*next))
    CLog::LogF(LOGWARNING, "Monitor: {} could not be written: {}", MonitorFile(), strerror(errno));
  if (!notice.empty())
    CGUIDialogKaiToast::QueueNotification(
        CGUIDialogKaiToast::Info,
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(246), notice, 10000);
  if (restart)
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RESTARTAPP);
  return KEEP_YES;
}
} // namespace

bool CDRMDisplayWatch::ArmMonitorConfirm(const std::string& previous, const std::string& chosen)
{
  if (previous.empty() || previous == chosen)
    return false;
  if (!WriteMonitorPending(CONFIRM::Arm(previous, chosen)))
  {
    CLog::LogF(LOGERROR, "Monitor: {} could not be written: {}", MonitorFile(), strerror(errno));
    return false;
  }
  CLog::LogF(LOGINFO,
             "Monitor: \"{}\" is noted down in place of \"{}\": the start that follows asks "
             "whether to keep it",
             chosen, previous);
  return true;
}

void CDRMDisplayWatch::ConfirmMonitor()
{
  bool present = false;
  const std::optional<CONFIRM::Pending> pending = ReadMonitorPending(present);
  if (!pending)
  {
    if (present)
    {
      CLog::LogF(LOGWARNING, "Monitor: {} cannot be read: it is forgotten", MonitorFile());
      RemoveMonitorPending();
    }
    return;
  }

  // What Kodi shows itself on, named as the looks name it, and whether that is the output that the
  // setting names (Default: whatever the start chose)
  const std::string setting = Asked();
  const DRMOutput shown = m_seen.Empty() ? m_inUse : LabelInUse(m_seen, m_node, m_inUse);
  const bool onNamed =
      !shown.name.empty() && (setting == CONFIRM::DEFAULT || IsAskedOutput(shown, setting));
  const std::string step = pending->step == CONFIRM::Step::CHOSEN ? "chosen" : "previous";
  CLog::LogF(LOGINFO,
             "Monitor: a start for \"{}\" (in place of \"{}\"), the {} one to be confirmed, "
             "asked {} time(s) before; the setting names \"{}\", Kodi shows itself on {}",
             pending->chosen, pending->previous, step, pending->tries, setting,
             shown.name.empty() ? std::string("no output") : QualifiedOutputName(shown));

  CONFIRM::Decision decision = CONFIRM::AtStart(pending, setting, onNamed);
  if (decision.act == CONFIRM::Act::ASK)
  {
    // (counted before it is put: a start that ends while it is open does not keep the monitor)
    if (!WriteMonitorPending(*decision.next))
      CLog::LogF(LOGWARNING, "Monitor: {} could not be written: {}", MonitorFile(),
                 strerror(errno));

    const std::string label = OutputLabel(shown, false);
    const std::string otherwise =
        decision.next->step == CONFIRM::Step::CHOSEN ? decision.next->previous : CONFIRM::DEFAULT;
    const auto giveUp = std::chrono::steady_clock::now() + KEEP_WAIT_TIME;
    int answer = KEEP_NOT_PUT;
    while (!m_bStop && answer == KEEP_NOT_PUT && std::chrono::steady_clock::now() < giveUp)
    {
      answer = CallApp([label, otherwise] { return AskKeepMonitor(label, otherwise); }, 30s);
      if (answer < 0)
        answer = KEEP_NOT_PUT;
      if (answer == KEEP_NOT_PUT)
        CThread::Sleep(1s);
    }
    if (m_bStop || answer == KEEP_STOPPING)
    {
      CLog::LogF(LOGINFO, "Monitor: Kodi stops before an answer: the next start asks again");
      return;
    }
    if (answer == KEEP_YES)
    {
      CLog::LogF(LOGINFO, "Monitor: the user keeps {}", QualifiedOutputName(shown));
      RemoveMonitorPending();
      return;
    }
    CLog::LogF(LOGINFO, "Monitor: {} is not kept ({})", QualifiedOutputName(shown),
               answer == KEEP_NO ? "no, back, or no answer in its time"
                                 : "the question could not be shown in time");
    decision = CONFIRM::AfterAnswer(*decision.next, false);
  }

  switch (decision.act)
  {
    case CONFIRM::Act::NOTHING:
      return;
    case CONFIRM::Act::DROP:
      CLog::LogF(LOGINFO, "Monitor: nothing to ask: the setting was changed by other means since, "
                          "or there is nothing to fall back to; it is forgotten");
      RemoveMonitorPending();
      return;
    case CONFIRM::Act::ASK:
      return;
    case CONFIRM::Act::BACK:
    case CONFIRM::Act::TO_DEFAULT:
    case CONFIRM::Act::BACK_QUIETLY:
    case CONFIRM::Act::TO_DEFAULT_QUIETLY:
      break;
  }

  // The setting is given its value, what the next start asks about is written (or nothing is),
  // and Kodi is started again where that is decided. Done by the application thread, however long
  // it takes to get to it: what is decided is not left half done.
  const bool restart =
      decision.act == CONFIRM::Act::BACK || decision.act == CONFIRM::Act::TO_DEFAULT;
  std::string notice;
  if (restart)
  {
    CLog::LogF(LOGINFO, "Monitor: the setting names \"{}\" again, and Kodi is started again{}",
               decision.setting,
               decision.next ? ": that start asks whether to keep it" : ", for the last time");
  }
  else
  {
    CLog::LogF(LOGINFO,
               "Monitor: the start did not take \"{}\" (Kodi shows itself on {}): the setting "
               "names \"{}\" again, without a start",
               setting, shown.name.empty() ? std::string("no output") : shown.name,
               decision.setting);
    notice = CGUIUtils::GetHadesString(39860, 31731);
    StringUtils::Replace(notice, "{0}", MonitorLabel(setting));
    StringUtils::Replace(notice, "{1}", MonitorLabel(decision.setting));
  }
  const std::string value = decision.setting;
  const std::optional<CONFIRM::Pending> next = decision.next;
  while (!m_bStop)
  {
    // (the notification is in the texts of the interface: once it is there)
    if (!notice.empty())
    {
      const int state = CallApp([] { return StateNow(); }, 5s);
      if (state < 0 || !(state & (STATE_UP | STATE_STOPPING)))
      {
        CThread::Sleep(1s);
        continue;
      }
    }
    if (CallApp([value, next, restart, notice] { return SetMonitor(value, next, restart, notice); },
                30s) >= 0)
      break;
  }
}

CDRMDisplayWatch::CDRMDisplayWatch(DRMOutput inUse,
                                   std::string node,
                                   std::string asked,
                                   DRMLook atStart)
  : CThread("DRMDisplayWatch"),
    m_inUse(std::move(inUse)),
    m_node(std::move(node)),
    m_seen(std::move(atStart)),
    m_asked(std::move(asked)),
    m_videoSeen(Now())
{
  Create();
}

CDRMDisplayWatch::~CDRMDisplayWatch()
{
  StopThread(true);
}

int64_t CDRMDisplayWatch::Now()
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

void CDRMDisplayWatch::SetAsked(const std::string& asked)
{
  std::unique_lock lock(m_section);
  m_asked = asked;
}

std::string CDRMDisplayWatch::Asked() const
{
  std::unique_lock lock(m_section);
  return m_asked;
}

void CDRMDisplayWatch::SetInUse(const DRMOutput& inUse)
{
  std::unique_lock lock(m_section);
  m_movedTo = inUse;
  // (what the display in use had when a video started is of the output before)
  m_inUseDolbyVision.store(-1, std::memory_order_relaxed);
}

int CDRMDisplayWatch::CallApp(std::function<int()> work, std::chrono::seconds toStart)
{
  const auto messenger = CServiceBroker::GetAppMessenger();
  if (!messenger)
    return -1;

  const auto call = std::make_shared<AppCall>();
  call->work = std::move(work);
  call->message.callback = &AppCall::Run;
  call->message.userptr = call.get();
  call->self = call;
  messenger->PostMsg(TMSG_CALLBACK, -1, -1, &call->message);

  // It is given up only while it has not been got to: once it runs it is left to end (the
  // question lasts as long as the user keeps moving in it).
  const auto giveUp = std::chrono::steady_clock::now() + toStart;
  while (true)
  {
    const int result = call->result.load();
    if (result >= 0)
      return result;

    if (result == AppCall::PENDING && (m_bStop || std::chrono::steady_clock::now() >= giveUp))
    {
      int expected = AppCall::PENDING;
      if (call->result.compare_exchange_strong(expected, AppCall::DROPPED))
        return -1;
      continue;
    }

    if (m_bStop)
      return -1;

    CThread::Sleep(100ms);
  }
}

std::vector<std::string> CDRMDisplayWatch::NoDisplayNotice() const
{
  if (m_inUse.name.empty())
    return {};

  // (it is the output in use, whatever it reports of itself)
  DRMOutput used = m_inUse;
  used.usable = true;
  if (RankOutput(used, Asked()) != OUTPUT_RANK_OWN_PANEL)
    return {};

  std::vector<std::string> empty = EmptyDisplayOutputs(m_seen.outputs);
  if (!empty.empty())
    CLog::LogF(LOGINFO,
               "Kodi is on {}, the panel of this machine: nothing is seen on {}; the user is told",
               m_inUse.name, StringUtils::Join(empty, ", "));
  return empty;
}

int CDRMDisplayWatch::Offer(const DRMOutput& output)
{
  const std::string name = QualifiedOutputName(output);
  const std::string plain = output.name;

  // (what is told once for a display, and how often its question was shown for nothing)
  const bool again = name == m_offered;
  if (!again)
  {
    m_offered = name;
    m_offerTries = 0;
  }
  const auto settled = [this](int what)
  {
    m_offered.clear();
    m_offerTries = 0;
    return what;
  };

  if (m_inUse.name.empty())
  {
    if (!again)
      CLog::LogF(LOGINFO,
                 "a display was connected to {} and Kodi shows itself on no output: Kodi is "
                 "started again once nothing plays",
                 name);

    switch (CallApp([name] { return RestartUnasked(name); }, 30s))
    {
      case ANSWER_MOVED_UNASKED:
        CLog::LogF(LOGINFO, "Kodi is started again to show itself on {}", name);
        return settled(OFFER_MOVED);
      case ANSWER_SPENT:
        CLog::LogF(LOGINFO,
                   "Kodi was started again unasked {} times since the system started, or once "
                   "for {}: not again",
                   UNASKED_MOVES, name);
        return settled(OFFER_SETTLED);
      case ANSWER_STOPPING:
        return settled(OFFER_SETTLED);
      default:
        // (something plays, or the application thread did not get to it)
        return OFFER_LATER;
    }
  }

  if (!again)
    CLog::LogF(LOGINFO,
               "a display was connected to {}, which Kodi would use rather than {}: the user is "
               "asked",
               name, m_inUse.name);

  const int answer = CallApp([plain, name] { return PutQuestion(plain, name); }, 30s);
  if (m_bStop)
    return settled(OFFER_SETTLED);

  switch (answer)
  {
    case ANSWER_MOVED:
      CLog::LogF(LOGINFO, "the user said to move: Kodi is started again to show itself on {}",
                 name);
      return settled(OFFER_MOVED);
    case ANSWER_MOVED_UNASKED:
      CLog::LogF(LOGINFO,
                 "nobody answered and nothing plays: Kodi is started again to show itself on {}",
                 name);
      return settled(OFFER_MOVED);
    case ANSWER_MOVED_UNSEEN:
      CLog::LogF(LOGINFO,
                 "the display of Kodi sleeps, so that nobody can be asked, and nothing plays: "
                 "Kodi is started again to show itself on {}",
                 name);
      return settled(OFFER_MOVED);
    case ANSWER_STAY:
      CLog::LogF(LOGINFO,
                 "Kodi stays on {}: {} is not offered again unless it is unplugged and plugged "
                 "in again",
                 m_inUse.name, name);
      m_declined.emplace_back(name);
      return settled(OFFER_SETTLED);
    case ANSWER_SPENT:
      CLog::LogF(LOGINFO,
                 "nobody answered; Kodi was started again unasked {} times since the system "
                 "started, or once for {}: it stays on {}",
                 UNASKED_MOVES, name, m_inUse.name);
      return settled(OFFER_SETTLED);
    case ANSWER_STOPPING:
      return settled(OFFER_SETTLED);
    case ANSWER_NONE:
    case ANSWER_LATER:
      // The question was shown and nothing came of it: not without end.
      if (++m_offerTries >= ASK_TRIES)
      {
        CLog::LogF(LOGINFO,
                   "the question was shown {} times and nothing came of it (nobody answered "
                   "while something played, or it was closed by something else): Kodi stays on "
                   "{}, and {} is not offered again unless it is unplugged and plugged in again",
                   m_offerTries, m_inUse.name, name);
        return settled(OFFER_SETTLED);
      }
      CLog::LogF(LOGINFO,
                 "the question was shown and nothing came of it (nobody answered while "
                 "something played, or it was closed by something else): asked again later");
      return OFFER_LATER;
    case ANSWER_DARK:
      if (!m_awaitsScreen)
        CLog::LogF(LOGINFO,
                   "the display of Kodi sleeps and Kodi does not move by itself any more: the "
                   "question is put when the display is awake");
      m_awaitsScreen = true;
      return OFFER_LATER;
    default:
      if (!again)
        CLog::LogF(LOGINFO, "the question cannot be put now (a video, a dialog, something that "
                            "plays behind a display that sleeps): it is put when it can be");
      return OFFER_LATER;
  }
}

void CDRMDisplayWatch::Process()
{
  try
  {
    // Hades: a monitor that only a start of Kodi could take is kept, or not, first
    ConfirmMonitor();
    Watch();
  }
  catch (const std::exception& error)
  {
    CLog::LogF(LOGERROR, "{}: a display that is connected from now on is not followed",
               error.what());
  }
}

void CDRMDisplayWatch::Watch()
{
  struct udev* udev = udev_new();
  struct udev_monitor* monitor = udev ? udev_monitor_new_from_netlink(udev, "udev") : nullptr;
  if (!monitor ||
      udev_monitor_filter_add_match_subsystem_devtype(monitor, "drm", "drm_minor") < 0 ||
      udev_monitor_enable_receiving(monitor) < 0)
  {
    CLog::LogF(LOGWARNING, "the graphics devices cannot be listened to: a display that is "
                           "connected from now on is not followed");
    if (monitor)
      udev_monitor_unref(monitor);
    if (udev)
      udev_unref(udev);
    return;
  }

  // What a later look is compared with: the outputs as the start saw them. Where that is not
  // known, a first look is taken here: at once where Kodi shows itself on no output (nothing
  // of it is in the way, and a display that answers a moment after the start is new then),
  // and else when one may be.
  unsigned int looks = 0;
  bool known = !m_seen.Empty();
  if (!known && m_inUse.name.empty() && !CDRMUtils::OtherDevicesPending())
  {
    m_seen = CDRMUtils::LookAtOutputs();
    known = !m_seen.Empty();
    if (known)
      CLog::LogF(LOGINFO, "look {} at the outputs: connected: {}", ++looks, Connected(m_seen));
  }

  std::vector<std::string> notice;
  if (known)
  {
    m_inUse = LabelInUse(m_seen, m_node, m_inUse);
    notice = NoDisplayNotice();
  }

  const int fd = udev_monitor_get_fd(monitor);
  const auto started = std::chrono::steady_clock::now();
  auto notBefore = started;
  auto noticeNext = started;
  int noticeTries = 0;
  unsigned int failedLooks = 0;
  std::chrono::seconds askAgain = ASK_AGAIN_TIME;
  // A look is owed while nothing is known, and after an event; and one at the start where
  // Kodi shows itself on no output: a display that came between the last look of the start
  // and this listening is in neither, and nothing else would ever tell of it.
  bool pending = !known || m_inUse.name.empty();
  // (no display is being offered any more: the next offer starts anew)
  const auto forgetOffer = [this, &askAgain]
  {
    m_offered.clear();
    m_offerTries = 0;
    m_awaitsScreen = false;
    askAgain = ASK_AGAIN_TIME;
  };

  while (!m_bStop)
  {
    struct pollfd wait = {fd, POLLIN, 0};
    const int ready = poll(&wait, 1, 500);
    if (m_bStop)
      break;

    if (ready < 0 && errno != EINTR)
    {
      CLog::LogF(LOGWARNING, "{}: a display that is connected from now on is not followed",
                 strerror(errno));
      break;
    }

    auto now = std::chrono::steady_clock::now();
    if (ready > 0)
    {
      if (!(wait.revents & POLLIN))
      {
        CLog::LogF(LOGWARNING, "the graphics devices are not heard any more: a display that is "
                               "connected from now on is not followed");
        break;
      }

      // (the socket does not block: this ends when nothing more is queued)
      while (struct udev_device* device = udev_monitor_receive_device(monitor))
      {
        const char* hotplug = udev_device_get_property_value(device, "HOTPLUG");
        if (hotplug && strcmp(hotplug, "1") == 0)
        {
          pending = true;
          notBefore = std::max(notBefore, now + SETTLE_TIME);
          // Hades: of the device in use, for the look at its display when a video starts
          const char* node = udev_device_get_devnode(device);
          if (!node || m_node == node)
            m_hotplugs.fetch_add(1, std::memory_order_relaxed);
        }
        udev_device_unref(device);
      }
    }

    // Hades: Kodi moved to another output of its device while it runs (SetInUse()): that one is
    // in use now, named as the looks name it, and an offer that was being made starts anew. The
    // displays seen stay as they were: the one Kodi left is no new one.
    {
      DRMOutput moved;
      {
        std::unique_lock lock(m_section);
        moved = std::exchange(m_movedTo, DRMOutput());
      }
      if (!moved.name.empty())
      {
        m_inUse = known ? LabelInUse(m_seen, m_node, moved) : moved;
        forgetOffer();
        notice.clear();
        CLog::LogF(LOGINFO, "Kodi shows itself on {} now", QualifiedOutputName(m_inUse));
      }
    }

    // What there is to tell, once the interface is there to tell it
    if (!notice.empty() && now >= noticeNext)
    {
      const std::vector<std::string> outputs = notice;
      if (CallApp([outputs] { return PutNotice(outputs); }, 5s) == NOTICE_DONE ||
          ++noticeTries >= 60)
        notice.clear();
      noticeNext = std::chrono::steady_clock::now() + RETRY_TIME;
      continue;
    }

    if (!pending || now < notBefore)
      continue;

    // Hades: what the display in use has now, where it was looked at again when a video started
    // (a TV that takes Dolby Vision since, or no longer): its output ranks as it does now
    if (const int dolbyVision = m_inUseDolbyVision.exchange(-1); dolbyVision >= 0)
      m_inUse.dolbyVision = dolbyVision != 0;

    // Nothing is looked at, and nothing is asked of Kodi, where no display could be a reason
    // to move. (What the settings name is told to this: SetAsked().)
    const std::string asked = Asked();
    if (!CanDoBetter(m_inUse, asked))
    {
      pending = !known;
      forgetOffer();
      continue;
    }

    if (CDRMUtils::OtherDevicesPending() && now - started < START_TIME)
    {
      notBefore = now + RETRY_TIME;
      continue;
    }

    const int64_t sinceVideo = Now() - m_videoSeen.load();
    const int64_t afterVideo =
        std::chrono::duration_cast<std::chrono::milliseconds>(AFTER_VIDEO_TIME).count();
    if (sinceVideo < afterVideo)
    {
      notBefore = now + std::chrono::milliseconds(afterVideo - sinceVideo);
      continue;
    }

    const int state = CallApp([] { return StateNow(); }, 5s);
    if (m_bStop)
      break;

    now = std::chrono::steady_clock::now();
    if (state >= 0 && (state & STATE_VIDEO))
    {
      m_videoSeen.store(Now());
      notBefore = now + AFTER_VIDEO_TIME;
      continue;
    }

    // (with no output there is no interface to wait for, and no dialog that anyone sees)
    if (state < 0 || (state & STATE_STOPPING) ||
        (!m_inUse.name.empty() && (!(state & STATE_UP) || (state & STATE_MODAL))))
    {
      notBefore = now + RETRY_TIME;
      continue;
    }

    // Nobody can be asked (Kodi shows itself on no output, or its display sleeps) and Kodi is
    // busy: it is not started again under that, so that there is nothing to look for yet. (The
    // first look is taken all the same: what it finds is what later looks are compared with.)
    if (known && (state & (STATE_PLAYING | STATE_BUSY)) &&
        (m_inUse.name.empty() || (state & STATE_DARK)))
    {
      notBefore = now + AFTER_VIDEO_TIME;
      continue;
    }

    // A question that waits for the display of Kodi to be awake (Offer())
    if (m_awaitsScreen)
    {
      if (state & STATE_DARK)
      {
        notBefore = now + AFTER_VIDEO_TIME;
        continue;
      }
      m_awaitsScreen = false;
    }

    DRMLook found = CDRMUtils::LookAtOutputs();
    if (found.Empty())
    {
      // The graphics devices could not be listed, or looking at them failed. It is tried
      // again, each time after longer; what is owed to an event is given up after a while,
      // the first look never.
      ++failedLooks;
      if (known && failedLooks >= LOOK_TRIES)
      {
        CLog::LogF(LOGWARNING,
                   "the outputs could not be looked at {} times in a row: not again until a "
                   "display is plugged in or out",
                   failedLooks);
        pending = false;
        failedLooks = 0;
        forgetOffer();
        continue;
      }
      if (failedLooks <= 3)
        CLog::LogF(LOGWARNING, "the outputs could not be looked at: tried again in {} s",
                   LookAgainSeconds(failedLooks));
      notBefore = std::chrono::steady_clock::now() +
                  std::chrono::seconds(LookAgainSeconds(failedLooks));
      continue;
    }
    failedLooks = 0;

    found = KeepWhatWasNotRead(m_seen, std::move(found));
    // (told without debug logging while it is rare: how often this looks is the first thing
    // to know when it does something that was not expected)
    CLog::LogF(++looks <= 20 ? LOGINFO : LOGDEBUG, "look {} at the outputs: connected: {}", looks,
               Connected(found));

    if (!known)
    {
      known = true;
      pending = false;
      m_seen = std::move(found);
      m_inUse = LabelInUse(m_seen, m_node, m_inUse);
      notice = NoDisplayNotice();
      continue;
    }

    pending = false;
    ForgetGone(m_declined, found);

    DRMOutput better;
    if (SameDevices(m_seen, found))
    {
      better = BetterNewOutput(m_seen, found, m_inUse, asked, m_declined);
    }
    else
    {
      CLog::LogF(LOGINFO, "the graphics devices are not the ones of the look before: nothing is "
                          "compared this time");
      m_inUse = LabelInUse(found, m_node, m_inUse);
    }
    DRMLook before = std::move(m_seen);
    m_seen = std::move(found);

    if (better.name.empty())
    {
      // (a display that was being offered has gone, or none was)
      forgetOffer();
      continue;
    }

    // The best of the displays that are new is offered; when that is settled and Kodi stays,
    // the next best of them, if there is one (two displays that were plugged in together).
    bool moved = false;
    std::vector<std::string> settled = m_declined;
    while (!better.name.empty() && !m_bStop)
    {
      // (another display than the one that was being offered: its waits start anew)
      if (QualifiedOutputName(better) != m_offered)
        askAgain = ASK_AGAIN_TIME;

      const int offer = Offer(better);
      if (offer == OFFER_MOVED)
      {
        moved = true;
        break;
      }

      if (offer == OFFER_LATER)
      {
        // Nothing came of it. Its display counts as not seen yet: it is new again at the next
        // look, when it is still there then, and only then is it offered again. So do the
        // lesser displays that were new with it and have not had their turn. One that was
        // settled in this look stays seen.
        const DRMLook looked = m_seen;
        std::vector<std::string> counted = settled;
        for (DRMOutput next = better; !next.name.empty();
             next = BetterNewOutput(before, looked, m_inUse, asked, counted))
        {
          m_seen = AsNotSeen(std::move(m_seen), next);
          counted.emplace_back(QualifiedOutputName(next));
        }
        pending = true;
        notBefore = std::chrono::steady_clock::now() + askAgain;
        askAgain = std::min<std::chrono::seconds>(askAgain * 2, ASK_AGAIN_MAX_TIME);
        break;
      }

      forgetOffer();
      settled.emplace_back(QualifiedOutputName(better));
      better = BetterNewOutput(before, m_seen, m_inUse, asked, settled);
    }
    if (moved)
      break;
  }

  udev_monitor_unref(monitor);
  udev_unref(udev);
}
