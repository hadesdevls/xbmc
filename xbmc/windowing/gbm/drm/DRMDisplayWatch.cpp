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
#include "DetectedProperty.h"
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

#if defined(HAS_DBUS)
#include "platform/linux/DBusUtil.h"
#endif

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

#include <dirent.h>
#include <fcntl.h>
#include <libudev.h>
#include <poll.h>
#include <sys/stat.h>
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
// file is in memory and goes when the system stops), and never twice for one output. (Hades: a
// move while Kodi runs counts as one: the same rules decide when it is made. And they are counted
// anew once someone has used Kodi: UsedSince().)
constexpr std::size_t UNASKED_MOVES = 2;
constexpr const char* MOVES_FILE = "/run/hades-display-moves";
// Hades: what Kodi, started on the panel of the machine for a display that went, knows of that
// display (DRMGoneNote), for its way back: in memory too, for one run of the system
constexpr const char* GONE_FILE = "/run/hades-display-gone";
// Hades: how often what keeps Kodi from the panel, while the display of its output is away, is
// asked again
constexpr int64_t GONE_RETRY_MS = 2000;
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
  ANSWER_MOVED_LIVE, //!< (Hades) the user said to move: Kodi moved while it runs
  ANSWER_MOVED_LIVE_UNASKED, //!< (Hades) nobody answered: Kodi moved while it runs
};

// What became of an offer (CDRMDisplayWatch::Offer())
enum : int
{
  OFFER_SETTLED, //!< Kodi stays, and the display is not offered again as it is
  OFFER_LATER, //!< nothing came of it: it is made again, when the display is still there then
  OFFER_MOVED, //!< Kodi is being started again
  OFFER_MOVED_LIVE, //!< (Hades) Kodi moved to it while it runs, and goes on
};

// Hades: what came of a start of Kodi on the panel of the machine for a display that went
// (MoveToPanel())
enum : int
{
  GONE_LATER, //!< not now: something plays, a dialog waits, Kodi's display sleeps...
  GONE_MOVED, //!< Kodi is being started again
  GONE_SPENT, //!< Kodi was started again unasked often enough already: it stays
  GONE_UNWRITTEN, //!< what tells the display could not be noted down: Kodi stays
  GONE_STOPPING,
};

// Something for the application thread to do. It is posted and never waited for: the result is
// looked for (CDRMDisplayWatch::CallApp()). It keeps itself until it has been done, so that it
// is there whatever has become of the watch by then; one that is still in the queue when Kodi
// stops is never done, and lets itself go (Discard()).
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

  // not to be run any more (Kodi stops): it is kept by the watch, if that still looks for the
  // result, and by nothing else
  static void Discard(void* data)
  {
    const std::shared_ptr<AppCall> call = std::move(static_cast<AppCall*>(data)->self);
  }
};

// The functions from here to the end of this namespace run on the application thread.

// Hades: since when a key counts as a use of Kodi (UsedSince()): its start, or its last move that
// nobody asked for
std::atomic<int64_t> movesSince{0};

int64_t NowMs()
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// Hades: the moves that nobody asked for are counted anew once someone has used Kodi after them
void ForgetMovesOnceUsed()
{
  const auto power = CServiceBroker::GetAppComponents().GetComponent<CApplicationPowerHandling>();
  const int64_t now = NowMs();
  if (!power || !UsedSince(now, power->GlobalIdleTime() * int64_t{1000}, movesSince.load()))
    return;
  movesSince.store(now);
  if (unlink(MOVES_FILE) == 0)
    CLog::LogF(LOGINFO, "Kodi was used since it was last started again or moved unasked: those "
                        "moves are counted anew");
}

int StateNow()
{
  if (g_application.IsStopping())
    return STATE_STOPPING;

  ForgetMovesOnceUsed();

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

// The outputs that Kodi was started again or moved for without anyone having said so, in this run
// of the system (Hades: since Kodi was last used, ForgetMovesOnceUsed())
std::vector<std::string> MovesMade()
{
  std::vector<std::string> made;
  std::ifstream file(MOVES_FILE);
  std::string line;
  while (std::getline(file, line))
  {
    if (!line.empty())
      made.emplace_back(line);
  }
  return made;
}

// Whether Kodi may be started again for this output without anyone having said so
bool CanMoveUnasked(const std::string& output)
{
  const std::vector<std::string> made = MovesMade();
  return made.size() < UNASKED_MOVES && std::ranges::find(made, output) == made.end();
}

// The same, and it is noted down when it may
bool SpendUnaskedMove(const std::string& output)
{
  if (!CanMoveUnasked(output))
    return false;

  movesSince.store(NowMs());
  std::ofstream file(MOVES_FILE, std::ios::app);
  file << output << '\n';
  file.flush();
  return file.good();
}

// Hades: Kodi takes the display: while it runs, where that was decided (HowToTake()) and can be
// done now, else by a start of Kodi, as it always was (RestartAfterLiveMove()). The log says which
// way, and why not the other. \param asked the user said to move. \return whether Kodi moved while
// it runs.
bool TakeDisplay(const std::string& plain,
                 const std::string& qualified,
                 DRMTake take,
                 const CDRMDisplayWatch::LiveMover& mover,
                 bool asked)
{
  DRMLiveMove result = DRMLiveMove::NOT_NOW;
  std::string why;
  if (take == DRMTake::LIVE)
  {
    if (mover)
    {
      const auto start = std::chrono::steady_clock::now();
      result = mover(plain, asked, why);
      if (result == DRMLiveMove::MOVED)
        CLog::LogF(LOGINFO, "Kodi shows itself on {} now, moved while it runs in {} ms", qualified,
                   std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - start)
                       .count());
    }
    else
      why = "this window system cannot move while Kodi runs";
  }
  if (!RestartAfterLiveMove(take, result))
    return true;

  if (take == DRMTake::LIVE)
    CLog::LogF(result == DRMLiveMove::NOT_NOW ? LOGINFO : LOGWARNING,
               "Kodi does not move to {} while it runs ({}): it is started again, which takes it",
               qualified, why.empty() ? std::string("no reason was given") : why);
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RESTARTAPP);
  return false;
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

  std::string text = CGUIUtils::GetHadesString(59981, 51708);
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
//
// Hades: where Kodi takes the display while it runs (take, HowToTake()), the question does not
// say that it restarts, and an answer moves it there (TakeDisplay()).
//
// Hades: where the display that Kodi shows itself on has gone (\param unseen), nobody sees the
// question, nor a dialog that is open: it is as with a display that sleeps.
int PutQuestion(const std::string& output,
                const std::string& qualified,
                DRMTake take,
                const CDRMDisplayWatch::LiveMover& mover,
                bool unseen)
{
  int state = StateNow();
  if (unseen)
    state = (state & ~STATE_MODAL) | STATE_DARK;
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

  const std::string heading = CGUIUtils::GetHadesString(59985, 51704);
  const bool live = take == DRMTake::LIVE;
  std::string text = unasked ? (live ? CGUIUtils::GetHadesString(61070, 53170)
                                     : CGUIUtils::GetHadesString(59984, 51705))
                             : (live ? CGUIUtils::GetHadesString(61071, 53171)
                                     : CGUIUtils::GetHadesString(59980, 51709));
  StringUtils::Replace(text, "{0}", output);
  StringUtils::Replace(text, "{1}", std::to_string(ASK_SECONDS));

  // (so that IsAutoClosed() tells of this time: nothing else puts it back)
  dialog->Reset();
  std::string closedHeading;
  std::string closedText;
  const unsigned int closes = dialog->GetClosed(closedHeading, closedText);
  const auto start = std::chrono::steady_clock::now();
  const CGUIDialogYesNo::DialogResult result = CGUIDialogYesNo::ShowAndGetInput(
      CVariant{heading}, CVariant{text}, CVariant{CGUIUtils::GetHadesString(59982, 51707)},
      CVariant{CGUIUtils::GetHadesString(59983, 51706)}, CVariant{""}, ASK_SECONDS * 1000,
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
      return TakeDisplay(output, qualified, take, mover, true) ? ANSWER_MOVED_LIVE : ANSWER_MOVED;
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

  return TakeDisplay(output, qualified, take, mover, false) ? ANSWER_MOVED_LIVE_UNASKED
                                                            : ANSWER_MOVED_UNASKED;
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

// Hades: Kodi is started again, which takes the panel of the machine, for a display that has
// stayed away (CDRMDisplayWatch::GoneToPanel()): never under something that plays, a dialog or a
// display that sleeps, and only where its way back is left too. What tells the display is noted
// down first: without it, its way back would be a question. \param dialog a dialog was open as that
// was decided, which nobody sees (GONE_PANEL_DIALOG_MS): it is not in the way
int MoveToPanel(const DRMGoneNote& note, bool dialog)
{
  const int state = StateNow();
  if (state & STATE_STOPPING)
    return GONE_STOPPING;
  if (!(state & STATE_UP) ||
      (state & (STATE_PLAYING | STATE_VIDEO | STATE_BUSY | STATE_DARK)) ||
      (!dialog && (state & STATE_MODAL)))
    return GONE_LATER;
  if (!RoomToPanelAndBack(MovesMade(), UNASKED_MOVES, note.panel, note.gone))
    return GONE_SPENT;

  bool written = false;
  {
    std::ofstream file(GONE_FILE, std::ios::trunc);
    file << GoneNoteText(note);
    file.flush();
    written = file.good();
  }
  if (!written)
  {
    unlink(GONE_FILE);
    return GONE_UNWRITTEN;
  }
  if (!SpendUnaskedMove(note.panel))
  {
    unlink(GONE_FILE);
    return GONE_SPENT;
  }

  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RESTARTAPP);
  return GONE_MOVED;
}

// Hades: Kodi goes back to the display that it was started on the panel for, which is there again
// (ReturnsUnasked()): without a question, in the count of the moves that nobody asked for, and not
// under something that plays or a dialog
int ReturnUnasked(const std::string& output,
                  const std::string& qualified,
                  DRMTake take,
                  const CDRMDisplayWatch::LiveMover& mover)
{
  const int state = StateNow();
  if (state & STATE_STOPPING)
    return ANSWER_STOPPING;
  if (!(state & STATE_UP) || (state & (STATE_PLAYING | STATE_VIDEO | STATE_MODAL | STATE_BUSY)))
    return ANSWER_NOT_PUT;
  if (!SpendUnaskedMove(qualified))
    return ANSWER_SPENT;

  return TakeDisplay(output, qualified, take, mover, false) ? ANSWER_MOVED_LIVE_UNASKED
                                                            : ANSWER_MOVED_UNASKED;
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

// Hades: the lid of the machine, as ACPI tells it, else as logind does (which knows a lid that is
// a switch of an input device too). \param[out] how where it was read, for the log
DRMLid ReadLid(std::string& how)
{
  bool open = false;
  bool closed = false;
  if (DIR* dir = opendir("/proc/acpi/button/lid"))
  {
    while (const dirent* entry = readdir(dir))
    {
      if (entry->d_name[0] == '.')
        continue;
      std::ifstream file(std::string("/proc/acpi/button/lid/") + entry->d_name + "/state");
      const std::string text((std::istreambuf_iterator<char>(file)),
                             std::istreambuf_iterator<char>());
      const DRMLid lid = LidOfAcpiState(text);
      open = open || lid == DRMLid::OPEN;
      closed = closed || lid == DRMLid::CLOSED;
    }
    closedir(dir);
  }
  if (open || closed)
  {
    how = "as ACPI tells it";
    return open ? DRMLid::OPEN : DRMLid::CLOSED;
  }
#if defined(HAS_DBUS)
  const CVariant lidClosed =
      CDBusUtil::GetVariant("org.freedesktop.login1", "/org/freedesktop/login1",
                            "org.freedesktop.login1.Manager", "LidClosed");
  if (lidClosed.isBoolean())
  {
    how = "as logind tells it";
    return lidClosed.asBoolean() ? DRMLid::CLOSED : DRMLid::OPEN;
  }
#endif
  how = "nothing tells it: it counts as open";
  return DRMLid::UNKNOWN;
}

// Hades: whether the system knows an output as a USB-C port (the link that the kernel makes where
// the port is described to it): told in the log, never asked for
bool OnTypeCPort(const std::string& node, const std::string& output)
{
  const std::string card = node.substr(node.find_last_of('/') + 1);
  struct stat info;
  return stat(("/sys/class/drm/" + card + "-" + output + "/typec_connector").c_str(), &info) == 0;
}

// ---- Hades: a monitor that the next start takes, to be kept or not (DRMMonitorConfirm.h)

namespace CONFIRM = MONITOR_CONFIRM;

// How long the question waits for an answer; how long, once the interface is up, a start waits
// for it to be shown (no other dialog open) before the monitor counts as not kept; and how often a
// start of Kodi that waits for what plays to end looks again
constexpr unsigned int KEEP_SECONDS = 15;
constexpr auto KEEP_WAIT_TIME = 90s;
constexpr auto PLAYING_WAIT_TIME = 2s;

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

std::optional<CONFIRM::Note> ReadMonitorNote(bool& present)
{
  std::ifstream file(MonitorFile());
  present = file.is_open();
  if (!present)
    return std::nullopt;
  std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  return CONFIRM::Parse(text);
}

// Written whole to the disk (synced), then put in place: a start finds the one before or this one
bool WriteMonitorNote(const CONFIRM::Note& note)
{
  const std::string path = MonitorFile();
  const std::string temp = path + ".new";
  const std::string text = CONFIRM::Serialize(note);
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

void RemoveMonitorNote()
{
  const std::string path = MonitorFile();
  if (unlink(path.c_str()) != 0 && errno != ENOENT)
    CLog::LogF(LOGWARNING, "Monitor: {} could not be removed: {}", path, strerror(errno));
}

const char* StageName(CONFIRM::Stage stage)
{
  return stage == CONFIRM::Stage::CHOSEN     ? "the monitor chosen"
         : stage == CONFIRM::Stage::PREVIOUS ? "the monitor of before"
                                             : "Default, without what was not kept";
}

// How a value of the setting is shown: by the display it names, as the settings list it
// (ValueLabel()); Default in the language of the user
std::string MonitorLabel(const DRMLook& look, const std::string& value)
{
  return value == CONFIRM::DEFAULT
             ? CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(571)
             : ValueLabel(look.outputs, value);
}

// The functions from here to the end of this namespace run on the application thread.

int AskKeepMonitor(const std::string& shown, const std::string& otherwise, bool toDefault)
{
  const int state = StateNow();
  if (state & STATE_STOPPING)
    return KEEP_STOPPING;
  if (!(state & STATE_UP) || (state & (STATE_MODAL | STATE_DARK)))
    return KEEP_NOT_PUT;

  std::string text =
      toDefault ? CGUIUtils::GetHadesString(59861, 51732) : CGUIUtils::GetHadesString(59859, 51730);
  StringUtils::Replace(text, "{0}", shown);
  StringUtils::Replace(text, "{1}", otherwise);
  namespace HELPERS = KODI::MESSAGING::HELPERS;
  const std::string heading = CGUIUtils::GetHadesString(59858, 51729);
  const HELPERS::DialogResponse answer = HELPERS::ShowYesNoDialogText(
      CVariant{heading}, CVariant{text}, CVariant{}, CVariant{}, KEEP_SECONDS * 1000);
  if (g_application.IsStopping())
    return KEEP_STOPPING;
  return answer == HELPERS::DialogResponse::CHOICE_YES ? KEEP_YES : KEEP_NO;
}

// The setting is given a value of a decision, taken as it is (no move, no question), and saved;
// then what is noted down is written or removed (in this order: a start finds what is noted down
// only with the setting that goes with it), and the user is told what there is to tell.
// KEEP_NO where what was to be noted down could not be. Where the setting could not be saved, what
// is noted down is not removed (a start without it would take the setting of before without a
// question; with it, the start takes what was decided).
int ApplyMonitor(const std::string& value,
                 const std::optional<CONFIRM::Note>& write,
                 bool remove,
                 const std::string& notice)
{
  if (g_application.IsStopping())
    return KEEP_STOPPING;
  const auto settingsComponent = CServiceBroker::GetSettingsComponent();
  const auto settings = settingsComponent ? settingsComponent->GetSettings() : nullptr;
  if (!settings)
    return KEEP_NOT_PUT;

  bool saved = true;
  if (!value.empty() && settings->GetString(CSettings::SETTING_VIDEOSCREEN_MONITOR) != value)
  {
    CONFIRM::g_quiet = true;
    settings->SetString(CSettings::SETTING_VIDEOSCREEN_MONITOR, value);
    CONFIRM::g_quiet = false;
    saved = settings->Save();
    if (!saved)
      CLog::LogF(LOGWARNING, "Monitor: the settings could not be saved with \"{}\"", value);
  }
  bool written = true;
  if (write && !(written = WriteMonitorNote(*write)))
    CLog::LogF(LOGWARNING, "Monitor: {} could not be written: {}", MonitorFile(), strerror(errno));
  if (remove && saved)
    RemoveMonitorNote();
  if (!notice.empty())
    CGUIDialogKaiToast::QueueNotification(
        CGUIDialogKaiToast::Info,
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(246), notice, 12000);
  return written ? KEEP_YES : KEEP_NO;
}

// The user is told that Kodi stays where it is, since what the next start would use could not be
// noted down
int TellUnwritten(const std::string& shown)
{
  std::string text = CGUIUtils::GetHadesString(59865, 51736);
  StringUtils::Replace(text, "{0}", shown);
  CGUIDialogKaiToast::QueueNotification(
      CGUIDialogKaiToast::Warning,
      CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(246), text, 12000);
  return KEEP_YES;
}

// Kodi is started again, but never under something that plays: not now while it does
int RestartUnlessPlaying()
{
  const int state = StateNow();
  if (state & STATE_STOPPING)
    return KEEP_STOPPING;
  if (state & STATE_PLAYING)
    return KEEP_NOT_PUT;
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RESTARTAPP);
  return KEEP_YES;
}
} // namespace

bool CDRMDisplayWatch::ArmMonitorConfirm(const std::string& previous, const std::string& chosen)
{
  if (previous.empty() || previous == chosen)
    return false;
  if (!WriteMonitorNote(CONFIRM::Arm(previous, chosen)))
  {
    CLog::LogF(LOGERROR, "Monitor: {} could not be written: {}", MonitorFile(), strerror(errno));
    return false;
  }
  CLog::LogF(LOGINFO,
             "Monitor: \"{}\" is noted down in place of \"{}\": the next start uses it and asks "
             "whether to keep it",
             chosen, previous);
  return true;
}

void CDRMDisplayWatch::ForgetMonitorConfirm()
{
  bool present = false;
  ReadMonitorNote(present);
  if (!present)
    return;
  RemoveMonitorNote();
  CLog::LogF(LOGINFO, "Monitor: the setting names the monitor Kodi shows itself on again: what was "
                      "noted down for the next start is forgotten");
}

CONFIRM::Begin CDRMDisplayWatch::BeginMonitorConfirm(const std::string& setting)
{
  bool present = false;
  const std::optional<CONFIRM::Note> note = ReadMonitorNote(present);
  CONFIRM::Begin begin = CONFIRM::AtBegin(note, present, setting);
  if (begin.drop)
  {
    CLog::LogF(LOGINFO,
               "Monitor: what was noted down for this start is forgotten ({}): the setting names "
               "\"{}\"",
               note ? "the setting was changed by other means since" : "it cannot be read",
               setting);
    RemoveMonitorNote();
    return begin;
  }
  if (!begin.active)
    return begin;

  // (written before anything else of this start: a start that ends before its question takes the
  // next value, and never this one again; where it cannot be written, this start does not take
  // this one either)
  const bool written = WriteMonitorNote(*begin.next);
  if (!written)
  {
    CLog::LogF(LOGERROR, "Monitor: {} could not be written ({}): {}", MonitorFile(),
               strerror(errno),
               begin.stage == CONFIRM::Stage::DEFAULT
                   ? "Default asks nothing, and is used"
                   : "this start does not use what it could not note down as tried, but what "
                     "comes after it");
    begin = CONFIRM::Unwritten(begin);
  }
  CLog::LogF(LOGINFO,
             "Monitor: this start uses \"{}\" ({}, in place of \"{}\"){}; {} {} where this one "
             "keeps nothing",
             begin.use, StageName(begin.stage), begin.note.chosen,
             begin.exclude.empty() ? std::string()
                                   : ", without " + StringUtils::Join(begin.exclude, ", "),
             written ? "the next start uses" : "nothing is noted down by it: the next would use",
             StageName(begin.next->stage));
  return begin;
}

void CDRMDisplayWatch::ConfirmMonitor()
{
  if (!m_confirm.active)
    return;

  // What Kodi shows itself on, named as the looks name it, and whether that is the output that the
  // value of this start names (Default: whatever the start chose)
  const DRMOutput shown = m_seen.Empty() ? m_inUse : LabelInUse(m_seen, m_node, m_inUse);
  const auto names = [&shown](const std::string& value)
  { return !shown.name.empty() && (value == CONFIRM::DEFAULT || IsAskedOutput(shown, value)); };
  const std::string shownName =
      shown.name.empty() ? std::string("no output") : QualifiedOutputName(shown);
  CONFIRM::Gui gui =
      CONFIRM::AtGui(m_confirm, names(m_confirm.use), names(m_confirm.note.previous));
  CONFIRM::Note current = gui.write ? *gui.write : *m_confirm.next;
  CLog::LogF(LOGINFO, "Monitor: this start shows Kodi on {}, for \"{}\" ({})", shownName,
             m_confirm.use, StageName(m_confirm.stage));

  std::string notice;
  if (gui.notTaken)
  {
    CLog::LogF(LOGINFO, "Monitor: the start could not take \"{}\": it is not kept", m_confirm.use);
    notice = CGUIUtils::GetHadesString(59860, 51731);
    StringUtils::Replace(notice, "{0}", MonitorLabel(m_seen, m_confirm.use));
    StringUtils::Replace(notice, "{1}", MonitorLabel(m_seen, gui.setting));
  }

  if (gui.act == CONFIRM::Act::ASK)
  {
    // What is noted down for the next start where this one keeps nothing, and the setting where
    // the start was on the monitor of before already, first: then the question
    if (gui.write || !gui.setting.empty() || !notice.empty())
    {
      const std::optional<CONFIRM::Note> write = gui.write;
      const std::string value = gui.setting;
      const auto apply = [value, write, notice]
      { return ApplyMonitor(value, write, false, notice); };
      while (!m_bStop && CallApp(apply, 30s) < 0)
      {
      }
    }

    // The question waits for the interface; once it is up, for no more than KEEP_WAIT_TIME before
    // the display counts as not kept (another dialog that stays open, a display that is asleep)
    const std::string label = MonitorLabel(m_seen, shownName);
    const bool toDefault = CONFIRM::After(current, gui.stage) == CONFIRM::Stage::DEFAULT;
    const std::string otherwise =
        toDefault ? std::string()
                  : MonitorLabel(m_seen, CONFIRM::ValueOf(current, CONFIRM::Stage::PREVIOUS));
    std::optional<std::chrono::steady_clock::time_point> giveUp;
    int answer = KEEP_NOT_PUT;
    while (!m_bStop && answer == KEEP_NOT_PUT &&
           (!giveUp || std::chrono::steady_clock::now() < *giveUp))
    {
      if (!giveUp)
      {
        const int state = CallApp([] { return StateNow(); }, 5s);
        if (state >= 0 && (state & STATE_STOPPING))
          return;
        if (state >= 0 && (state & STATE_UP))
          giveUp = std::chrono::steady_clock::now() + KEEP_WAIT_TIME;
      }
      if (giveUp)
      {
        answer = CallApp([label, otherwise, toDefault]
                         { return AskKeepMonitor(label, otherwise, toDefault); },
                         30s);
        if (answer < 0)
          answer = KEEP_NOT_PUT;
      }
      if (answer == KEEP_NOT_PUT)
        CThread::Sleep(1s);
    }
    if (m_bStop || answer == KEEP_STOPPING)
    {
      CLog::LogF(LOGINFO, "Monitor: Kodi stops before an answer: the next start uses {}",
                 StageName(current.stage));
      return;
    }
    if (answer == KEEP_YES)
      CLog::LogF(LOGINFO, "Monitor: the user keeps {}", shownName);
    else
      CLog::LogF(LOGINFO, "Monitor: {} is not kept ({})", shownName,
                 answer == KEEP_NO ? "no, back, or no answer in its time"
                                   : "the question could not be shown in time");
    gui = CONFIRM::AfterAnswer(current, gui.stage, answer == KEEP_YES,
                               shown.name.empty() ? std::string() : QualifiedOutputName(shown));
    notice.clear();
  }

  if (gui.act == CONFIRM::Act::FINAL)
  {
    // Neither was kept: the setting is Default from now on, as at a start where none is named,
    // and the user is told what happened
    // (each display once: one may be noted down by its value and by the name of its output)
    std::vector<std::string> refused;
    const auto add = [this, &refused](const std::string& name)
    {
      std::string label = MonitorLabel(m_seen, name);
      if (std::ranges::find(refused, label) == refused.end())
        refused.emplace_back(std::move(label));
    };
    for (const std::string& name : m_confirm.note.refused)
      add(name);
    if (gui.notTaken)
      add(m_confirm.use);
    if (refused.empty())
      add(m_confirm.note.chosen);
    const std::string now = MonitorLabel(m_seen, shownName);
    if (refused.size() > 1)
    {
      notice = CGUIUtils::GetHadesString(59863, 51734);
      StringUtils::Replace(notice, "{0}", refused[0]);
      StringUtils::Replace(notice, "{1}", refused[1]);
      StringUtils::Replace(notice, "{2}", now);
    }
    else
    {
      notice = CGUIUtils::GetHadesString(59864, 51735);
      StringUtils::Replace(notice, "{0}", refused[0]);
      StringUtils::Replace(notice, "{1}", now);
    }
    CLog::LogF(LOGINFO,
               "Monitor: {} not kept: the setting is Default from now on, and Kodi stays on {}, "
               "which the start chose without {}",
               StringUtils::Join(refused, ", "), shownName,
               m_confirm.exclude.empty() ? std::string("anything left out")
                                         : StringUtils::Join(m_confirm.exclude, ", "));
  }
  else if (gui.act == CONFIRM::Act::RESTART)
    CLog::LogF(LOGINFO, "Monitor: the setting names \"{}\" now, and Kodi is started again once "
                        "nothing plays (the next start uses {})",
               gui.setting, StageName(gui.write->stage));
  else if (gui.act == CONFIRM::Act::NOTHING && gui.remove)
    CLog::LogF(LOGINFO, "Monitor: \"{}\" is kept: nothing is noted down any more", gui.setting);

  // The setting, what is noted down and what is told, by the application thread however long it
  // takes to get to it: what was decided is not left half done
  int applied = -1;
  {
    const std::string value = gui.setting;
    const std::optional<CONFIRM::Note> write = gui.write;
    const bool remove = gui.remove;
    const auto apply = [value, write, remove, notice]
    { return ApplyMonitor(value, write, remove, notice); };
    while (!m_bStop && (applied = CallApp(apply, 30s)) < 0)
    {
    }
  }

  // ... and a start of Kodi, never under something that plays (where Kodi stops before what plays
  // ends, the next start takes what is noted down), and only where what that start uses was noted
  // down: otherwise it would take what this one took, and so on (Kodi stays, and says so)
  if (gui.act == CONFIRM::Act::RESTART && applied == KEEP_NO)
  {
    CLog::LogF(LOGERROR, "Monitor: what the next start uses could not be noted down: Kodi is not "
                         "started again, and stays on {}",
               shownName);
    const std::string label = MonitorLabel(m_seen, shownName);
    while (!m_bStop && CallApp([label] { return TellUnwritten(label); }, 30s) < 0)
    {
    }
    return;
  }
  while (!m_bStop && gui.act == CONFIRM::Act::RESTART)
  {
    const int done = CallApp([] { return RestartUnlessPlaying(); }, 30s);
    if (done == KEEP_YES || done == KEEP_STOPPING)
      break;
    CThread::Sleep(PLAYING_WAIT_TIME);
  }
}

CDRMDisplayWatch::CDRMDisplayWatch(DRMOutput inUse,
                                   std::string node,
                                   std::string asked,
                                   DRMLook atStart,
                                   MONITOR_CONFIRM::Begin confirm,
                                   LiveMover moveLive)
  : CThread("DRMDisplayWatch"),
    m_confirm(std::move(confirm)),
    m_moveLive(std::move(moveLive)),
    m_inUse(std::move(inUse)),
    m_node(std::move(node)),
    m_seen(std::move(atStart)),
    m_asked(std::move(asked)),
    m_videoSeen(Now())
{
  movesSince.store(Now());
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
  call->message.discard = &AppCall::Discard;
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

int CDRMDisplayWatch::Offer(const DRMOutput& output, DRMTake take, const char* whyNot)
{
  const std::string name = QualifiedOutputName(output);
  const std::string plain = output.name;
  // (Hades: how it would be taken, for the log)
  const std::string how =
      take == DRMTake::LIVE
          ? std::string("Kodi moves there while it runs")
          : std::string("a start of Kodi takes it: ") + (whyNot ? whyNot : "no reason was given");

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
                   "Kodi was moved or started again unasked {} times since the system started, or "
                   "once for {}: not again",
                   UNASKED_MOVES, name);
        return settled(OFFER_SETTLED);
      case ANSWER_STOPPING:
        return settled(OFFER_SETTLED);
      default:
        // (something plays, or the application thread did not get to it)
        return OFFER_LATER;
    }
  }

  // Hades: the display that Kodi was started on the panel of the machine for is back on its output
  // (GoneToPanel()): Kodi goes back to it without a question, in the count of the moves that nobody
  // asked for. Where that count is spent, the user is asked, as for another display.
  if (ReturnsUnasked(m_goneNote, m_inUse, output))
  {
    if (!again)
      CLog::LogF(LOGINFO,
                 "the display of {} is there again, the one that Kodi was started on {} for: Kodi "
                 "goes back to it without asking, once nothing plays ({})",
                 name, m_inUse.name, how);
    const LiveMover mover = m_moveLive;
    const int answer = CallApp(
        [plain, name, take, mover] { return ReturnUnasked(plain, name, take, mover); }, 30s);
    if (m_bStop)
      return settled(OFFER_SETTLED);

    switch (answer)
    {
      case ANSWER_MOVED_LIVE_UNASKED:
        CLog::LogF(LOGINFO, "Kodi shows itself on {} again, without a restart", name);
        ForgetGoneNote("Kodi is back on it");
        return settled(OFFER_MOVED_LIVE);
      case ANSWER_MOVED_UNASKED:
        CLog::LogF(LOGINFO, "Kodi is started again to show itself on {} again", name);
        ForgetGoneNote("Kodi is back on it");
        return settled(OFFER_MOVED);
      case ANSWER_STOPPING:
        return settled(OFFER_SETTLED);
      case ANSWER_SPENT:
        CLog::LogF(LOGINFO,
                   "Kodi was moved or started again unasked {} times since the system started, or "
                   "once for {}: it does not go back by itself, the user is asked",
                   UNASKED_MOVES, name);
        ForgetGoneNote("the moves that nobody asked for are spent");
        break;
      default:
        // (something plays, a dialog waits, or the application thread did not get to it)
        return OFFER_LATER;
    }
  }

  if (!again)
    CLog::LogF(LOGINFO,
               "a display was connected to {}, which Kodi would use rather than {}: the user is "
               "asked ({})",
               name, m_inUse.name, how);

  const LiveMover mover = m_moveLive;
  const bool unseen = m_goneAt.load(std::memory_order_acquire) != 0;
  const int answer = CallApp([plain, name, take, mover, unseen]
                             { return PutQuestion(plain, name, take, mover, unseen); }, 30s);
  if (m_bStop)
    return settled(OFFER_SETTLED);

  switch (answer)
  {
    case ANSWER_MOVED_LIVE:
      CLog::LogF(LOGINFO, "the user said to move: Kodi shows itself on {}, without a restart", name);
      return settled(OFFER_MOVED_LIVE);
    case ANSWER_MOVED_LIVE_UNASKED:
      CLog::LogF(LOGINFO,
                 "nobody answered and nothing plays: Kodi shows itself on {}, without a restart",
                 name);
      return settled(OFFER_MOVED_LIVE);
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
                 "nobody answered; Kodi was moved or started again unasked {} times since the "
                 "system started, or once for {}: it stays on {}",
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

void CDRMDisplayWatch::RememberInUseDisplay(const DRMLook& look)
{
  for (std::size_t i = 0; i < look.nodes.size() && i < look.outputs.size() && i < look.read.size();
       ++i)
  {
    if (look.nodes[i] != m_node || !look.read[i])
      continue;
    for (const DRMOutput& output : look.outputs[i])
    {
      if (output.name == m_inUse.name && output.connected && !output.edid.empty())
        m_inUseEdid = output.edid;
    }
  }
}

void CDRMDisplayWatch::TakeGoneNote()
{
  std::ifstream file(GONE_FILE);
  if (!file.is_open())
    return;
  const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  file.close();

  m_goneNote = ParseGoneNote(text);
  if (!m_goneNote.panel.empty() && !m_inUse.name.empty() &&
      m_goneNote.panel == QualifiedOutputName(m_inUse))
  {
    CLog::LogF(LOGINFO,
               "Kodi is on {} because the display of {} went: it goes back to that display by "
               "itself when the same display is there again, and asks for another one",
               m_goneNote.panel, m_goneNote.gone);
    return;
  }
  ForgetGoneNote("Kodi is not on the panel that it was started on for it");
}

void CDRMDisplayWatch::ForgetGoneNote(const char* why)
{
  if (!m_goneNote.gone.empty())
    CLog::LogF(LOGINFO, "Kodi does not go back to {} by itself any more: {}", m_goneNote.gone, why);
  m_goneNote = {};
  if (unlink(GONE_FILE) != 0 && errno != ENOENT)
    CLog::LogF(LOGWARNING, "{} could not be removed: {}", GONE_FILE, strerror(errno));
}

bool CDRMDisplayWatch::GoneToPanel()
{
  const int64_t goneAt = m_goneAt.load(std::memory_order_acquire);
  if (goneAt != m_goneFor)
  {
    // (it went again, or it is back: what was decided for the time before is of no use)
    m_goneFor = goneAt;
    m_goneSettled = false;
    m_goneQuietFrom = goneAt;
    m_goneCheckAt = goneAt + GONE_PANEL_MS;
    m_goneWaitTold.clear();
    if (goneAt != 0)
      CLog::LogF(LOGINFO,
                 "the display of {} has gone ({}): where it stays away {} s with nothing played and "
                 "the lid of the machine open, Kodi shows itself on the panel of the machine",
                 m_inUse.name,
                 OnTypeCPort(m_node, m_inUse.name)
                     ? "the system knows its connector as a USB-C port"
                     : "the system does not say whether its connector is a USB-C port",
                 GONE_PANEL_MS / 1000);
  }
  if (goneAt == 0 || m_goneSettled || Now() < m_goneCheckAt)
    return false;

  DRMGoneFacts facts;
  facts.driver = DriverOfDevice(m_inUse.device);
  facts.type = m_inUse.type;
  facts.knownDisplay = !m_inUseEdid.empty();

  // What Kodi does (on the application thread)
  const int state = CallApp([] { return StateNow(); }, 5s);
  if (m_bStop)
    return false;
  const int64_t now = Now();
  m_goneCheckAt = now + GONE_RETRY_MS;
  if (state < 0)
    return false;
  if (state & STATE_STOPPING)
  {
    m_goneSettled = true;
    return false;
  }
  facts.playing = (state & (STATE_PLAYING | STATE_VIDEO)) != 0;
  facts.asleep = (state & STATE_DARK) != 0;
  facts.busy = !(state & STATE_UP) || (state & STATE_BUSY) != 0;
  facts.dialog = (state & STATE_MODAL) != 0;
  // (the time away counts from the end of what played, and from the waking of the display)
  if (facts.playing || facts.asleep)
    m_goneQuietFrom = now;
  m_goneQuietFrom = std::max(m_goneQuietFrom, m_videoSeen.load(std::memory_order_relaxed));
  facts.quietMs = now - m_goneQuietFrom;
  // (known before the outputs are looked at: none is probed again and again while it is so)
  facts.spent = MovesMade().size() + 2 > UNASKED_MOVES;
  // (the lid is read only where nothing else keeps Kodi from the panel now)
  std::string lidHow = "not read";
  if (!facts.playing && !facts.asleep && !facts.busy && facts.quietMs >= GONE_PANEL_MS)
    facts.lid = ReadLid(lidHow);

  const char* why = nullptr;
  DRMGoneStep step = WhenInUseGone(facts, why);
  DRMOutput inUse = m_inUse;
  DRMOutput panel;
  if (step == DRMGoneStep::LOOK)
  {
    const DRMLook look = CDRMUtils::LookAtOutputs();
    const int connected = ConnectedInLook(look, m_node, m_inUse.name);
    if (connected < 0)
    {
      why = "the outputs of the graphics device in use could not be looked at";
      step = DRMGoneStep::WAIT;
    }
    else
    {
      // (named as the look names them)
      inUse = LabelInUse(look, m_node, m_inUse);
      panel = PanelOfDevice(look, m_node);
      facts.looked = true;
      facts.gone = connected == 0;
      facts.panel = !panel.name.empty();
      facts.budget = facts.panel && RoomToPanelAndBack(MovesMade(), UNASKED_MOVES,
                                                        QualifiedOutputName(panel),
                                                        QualifiedOutputName(inUse));
      step = WhenInUseGone(facts, why);
    }
  }

  switch (step)
  {
    case DRMGoneStep::WAIT:
    case DRMGoneStep::LOOK:
      if (why && m_goneWaitTold != why)
      {
        m_goneWaitTold = why;
        CLog::LogF(LOGINFO,
                   "the display of {} has been away {} s: Kodi is not shown on the panel of the "
                   "machine now: {}",
                   m_inUse.name, (now - m_goneFor) / 1000, why);
      }
      // (asked again when its time can have come; a display that is there again, whose output
      // the window system has not turned on yet, is not probed every moment)
      m_goneCheckAt = facts.looked && !facts.gone
                          ? now + GONE_PANEL_MS
                          : std::max(now + GONE_RETRY_MS, m_goneQuietFrom + GONE_PANEL_MS);
      return false;
    case DRMGoneStep::STAY:
      m_goneSettled = true;
      CLog::LogF(LOGINFO, "the display of {} has gone: Kodi stays on it, off, until it is back: {}",
                 m_inUse.name, why ? why : "no reason was given");
      return false;
    case DRMGoneStep::PANEL:
      break;
  }

  const DRMGoneNote note{QualifiedOutputName(panel), QualifiedOutputName(inUse), m_inUseEdid};
  const bool dialog = facts.dialog;
  const int result = CallApp([note, dialog] { return MoveToPanel(note, dialog); }, 5s);
  if (m_bStop)
    return false;

  switch (result)
  {
    case GONE_MOVED:
      CLog::LogF(LOGINFO,
                 "the display of {} has been away {} s with nothing played, and the lid of the "
                 "machine is {} ({}): Kodi is started again, which shows it on {}, the panel of the "
                 "machine; it goes back by itself when the same display is there again",
                 m_inUse.name, (now - m_goneFor) / 1000,
                 facts.lid == DRMLid::OPEN ? "open" : "not known", lidHow, panel.name);
      return true;
    case GONE_SPENT:
      m_goneSettled = true;
      CLog::LogF(LOGINFO,
                 "the display of {} has gone: Kodi stays on it, off, until it is back: it was "
                 "started again or moved unasked already in this run of the system",
                 m_inUse.name);
      return false;
    case GONE_UNWRITTEN:
      m_goneSettled = true;
      CLog::LogF(LOGWARNING,
                 "{} could not be written, without which the way back to the display of {} would "
                 "be a question: Kodi stays on it, off, until it is back",
                 GONE_FILE, m_inUse.name);
      return false;
    case GONE_STOPPING:
      m_goneSettled = true;
      return false;
    default:
      // (something came in the way since, or the application thread did not get to it: asked
      // again)
      return false;
  }
}

bool CDRMDisplayWatch::LookForUsb()
{
  const int64_t afterVideo =
      std::chrono::duration_cast<std::chrono::milliseconds>(AFTER_VIDEO_TIME).count();
  const int64_t retry = std::chrono::duration_cast<std::chrono::milliseconds>(RETRY_TIME).count();
  if (const int64_t sinceVideo = Now() - m_videoSeen.load(); sinceVideo < afterVideo)
  {
    m_usbLook.Later(Now() + afterVideo - sinceVideo);
    return false;
  }
  if (CDRMUtils::OtherDevicesPending())
  {
    m_usbLook.Later(Now() + retry);
    return false;
  }
  const int state = CallApp([] { return StateNow(); }, 5s);
  if (m_bStop)
    return false;
  if (state >= 0 && (state & STATE_VIDEO))
    m_videoSeen.store(Now());
  // (nor while Kodi has put its display to sleep: a monitor whose USB hub sleeps with it is not to be
  // woken by being asked)
  if (state < 0 || (state & (STATE_STOPPING | STATE_VIDEO | STATE_DARK)))
  {
    m_usbLook.Later(Now() + ((state < 0 || (state & STATE_STOPPING)) ? retry : afterVideo));
    return false;
  }

  const DRMLook look = CDRMUtils::LookAtOutputs();
  m_usbLook.Looked(Now());
  const int connected = ConnectedInLook(look, m_node, m_inUse.name);
  const bool gone = m_goneAt.load(std::memory_order_acquire) != 0;
  if (!OtherThanKnown(connected, gone, EdidInLook(look, m_node, m_inUse.name), m_inUseEdid))
  {
    CLog::LogF(LOGDEBUG, "a USB device came or went: the display of {} is as it was", m_inUse.name);
    return false;
  }
  CLog::LogF(LOGINFO,
             "a USB device came or went and the graphics driver told of nothing: {}, which counts as "
             "a hot-plug event of {}",
             connected == 0 ? "the display in use has gone"
             : gone         ? "the display that had gone is there again"
                            : "the display in use is another one, or has other modes",
             m_inUse.name);
  RememberInUseDisplay(look);
  return true;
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

  // Hades: ... and the USB devices, which AR glasses and many monitors on a USB-C port are too
  // (CUsbLook). Without them it is as before.
  if (udev_monitor_filter_add_match_subsystem_devtype(monitor, "usb", "usb_device") < 0 ||
      udev_monitor_filter_update(monitor) < 0)
    CLog::LogF(LOGDEBUG, "the USB devices cannot be listened to");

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
  // Hades: what tells the display in use from another one
  m_inUseEdid = m_inUse.edid;
  if (known)
  {
    m_inUse = LabelInUse(m_seen, m_node, m_inUse);
    notice = NoDisplayNotice();
    // Hades: ... as the look found it, and what is known of a display that Kodi was started on
    // the panel for
    RememberInUseDisplay(m_seen);
    TakeGoneNote();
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
        // Hades: a USB device that came or went
        if (const char* subsystem = udev_device_get_subsystem(device);
            subsystem && strcmp(subsystem, "usb") == 0)
        {
          const char* action = udev_device_get_action(device);
          if (action && (strcmp(action, "add") == 0 || strcmp(action, "remove") == 0) &&
              CUsbLook::Applies(DriverOfDevice(m_inUse.device), m_inUse.type))
            m_usbLook.Usb(Now());
          udev_device_unref(device);
          continue;
        }

        const char* hotplug = udev_device_get_property_value(device, "HOTPLUG");
        if (hotplug && strcmp(hotplug, "1") == 0)
        {
          pending = true;
          notBefore = std::max(notBefore, now + SETTLE_TIME);
          // Hades: of the device in use, for the look at its display when a video starts
          const char* node = udev_device_get_devnode(device);
          if (!node || m_node == node)
          {
            // (its time first: whoever sees the event counted sees when it came)
            m_lastHotplug.store(Now(), std::memory_order_relaxed);
            m_hotplugs.fetch_add(1, std::memory_order_release);
            m_usbLook.Heard(Now());
            // (the kernel looked at the display before it sent the event: what it wrote then of
            // the converter behind the port is read again when it is asked next)
            CDetectedProperty::DisplayLooked();
          }
        }
        udev_device_unref(device);
      }
    }

    // Hades: Kodi probed the outputs of its device after an event and one changed (LookAgain())
    if (m_lookAgain.exchange(false, std::memory_order_acq_rel))
      pending = true;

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
        // Hades: ... whose display is the one to tell from another now; what was known of a
        // display that Kodi was started on the panel for is of no use any more
        m_inUseEdid = m_inUse.edid;
        m_goneAt.store(0, std::memory_order_release);
        ForgetGoneNote("Kodi moved to another output");
      }
    }

    // Hades: the display of the output in use has stayed away: Kodi on the panel of the machine
    if (GoneToPanel())
      break;

    // Hades: a USB device came or went, and the display of the output in use with it, of which the
    // graphics driver told nothing: as after an event of its own
    if (m_usbLook.Due(Now()) && LookForUsb())
    {
      pending = true;
      m_lastHotplug.store(Now(), std::memory_order_relaxed);
      m_hotplugs.fetch_add(1, std::memory_order_release);
      CDetectedProperty::DisplayLooked();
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

    // (with no output there is no interface to wait for, and no dialog that anyone sees; Hades: nor
    // where the display of the output in use has gone)
    const bool unseen = m_goneAt.load(std::memory_order_acquire) != 0;
    if (state < 0 || (state & STATE_STOPPING) ||
        (!m_inUse.name.empty() &&
         (!(state & STATE_UP) || ((state & STATE_MODAL) && !unseen))))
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
      RememberInUseDisplay(m_seen);
      TakeGoneNote();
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
    RememberInUseDisplay(m_seen);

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

      // Hades: while Kodi runs, where it ends as a start would end it; else by a start of Kodi
      const char* whyNot = nullptr;
      const DRMTake take = HowToTake(m_seen, m_node, m_inUse, better, asked, whyNot);
      const int offer = Offer(better, take, whyNot);
      if (offer == OFFER_MOVED)
      {
        moved = true;
        break;
      }
      if (offer == OFFER_MOVED_LIVE)
      {
        // Kodi runs on, on that output (CWinSystemGbm::AdoptOutput() tells it with SetInUse(),
        // taken at the top of the next turn). The lesser displays that were new with it are no
        // reason to move from it.
        forgetOffer();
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
