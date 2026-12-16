/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DRMDisplayWatch.h"

#include "DRMUtils.h"
#include "ServiceBroker.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogYesNo.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <algorithm>
#include <chrono>
#include <errno.h>
#include <exception>
#include <fstream>
#include <memory>
#include <mutex>
#include <string.h>
#include <utility>

#include <libudev.h>
#include <poll.h>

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
// How often the question is put when it could not be shown or nobody could be moved, and how
// long after the time before
constexpr int ASK_TRIES = 3;
constexpr auto ASK_AGAIN_TIME = 30s;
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
};

enum : int
{
  ANSWER_NOT_SHOWN, //!< the question could not be put, or was not answered by anyone
  ANSWER_LATER, //!< nobody answered, and Kodi cannot be moved now
  ANSWER_STAY,
  ANSWER_SPENT, //!< nobody answered, and Kodi was started again unasked often enough already
  ANSWER_MOVED, //!< the user said to move: Kodi is being started again
  ANSWER_MOVED_UNASKED, //!< nobody answered: Kodi is being started again
  NOTICE_LATER,
  NOTICE_DONE,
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

  return state;
}

// Whether Kodi may be started again for this output without anyone having said so, which is
// noted down when it may
bool SpendUnaskedMove(const std::string& output)
{
  std::vector<std::string> made;
  {
    std::ifstream file(MOVES_FILE);
    std::string line;
    while (std::getline(file, line))
    {
      if (!line.empty())
        made.emplace_back(line);
    }
  }

  if (made.size() >= UNASKED_MOVES || std::ranges::find(made, output) != made.end())
    return false;

  std::ofstream file(MOVES_FILE, std::ios::app);
  file << output << '\n';
  file.flush();
  return file.good();
}

int PutNotice(const std::vector<std::string>& outputs)
{
  if (g_application.IsStopping())
    return NOTICE_DONE;

  const auto gui = CServiceBroker::GetGUI();
  if (!gui || !gui->GetSkinInfo())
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

// The question. To move is the button that says yes, and the one that has the focus: only a
// press of it sets the dialog as confirmed. A dialog that was closed in any other way has "no"
// for its answer: by the other button, by something that closes dialogs, or by its own time
// running out, which alone is told apart (CGUIDialog::IsAutoClosed()).
int PutQuestion(const std::string& output, const std::string& qualified)
{
  const int state = StateNow();
  if (!(state & STATE_UP) || (state & (STATE_STOPPING | STATE_VIDEO | STATE_MODAL)))
    return ANSWER_NOT_SHOWN;

  // It is one dialog for all of Kodi: a question that is open in it is not written over.
  auto* dialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogYesNo>(
      WINDOW_DIALOG_YES_NO);
  if (!dialog || dialog->IsDialogRunning())
    return ANSWER_NOT_SHOWN;

  const std::string heading = CGUIUtils::GetHadesString(39985, 31704);
  std::string text = CGUIUtils::GetHadesString(39984, 31705);
  StringUtils::Replace(text, "{0}", output);
  StringUtils::Replace(text, "{1}", std::to_string(ASK_SECONDS));

  // (so that IsAutoClosed() tells of this time: nothing else puts it back)
  dialog->Reset();
  const auto start = std::chrono::steady_clock::now();
  const CGUIDialogYesNo::DialogResult result = CGUIDialogYesNo::ShowAndGetInput(
      CVariant{heading}, CVariant{text}, CVariant{CGUIUtils::GetHadesString(39982, 31707)},
      CVariant{CGUIUtils::GetHadesString(39983, 31706)}, CVariant{""}, ASK_SECONDS * 1000,
      CONTROL_YES_BUTTON);

  // Kodi may have been told to stop from within the question.
  if (g_application.IsStopping())
    return ANSWER_STAY;

  const auto gui = CServiceBroker::GetGUI();
  dialog = gui ? gui->GetWindowManager().GetWindow<CGUIDialogYesNo>(WINDOW_DIALOG_YES_NO)
               : nullptr;
  // Something else put its own question in the dialog meanwhile (what was answered was that
  // one), or the answer came sooner than a person gives one: no answer to this.
  if (!dialog || dialog->GetHeading() != heading ||
      std::chrono::steady_clock::now() - start < TOO_SOON_TIME)
    return ANSWER_NOT_SHOWN;

  if (result == CGUIDialogYesNo::DIALOG_RESULT_YES)
  {
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RESTARTAPP);
    return ANSWER_MOVED;
  }

  if (result != CGUIDialogYesNo::DIALOG_RESULT_NO || !dialog->IsAutoClosed())
    return ANSWER_STAY;

  // Nobody answered in all that time: the screen of the question may be one that nobody sees.
  // Kodi moves, unless something plays or another dialog waits now, and not without end.
  if (StateNow() & (STATE_PLAYING | STATE_MODAL))
    return ANSWER_LATER;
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
    return ANSWER_STAY;
  if (state & STATE_PLAYING)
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
} // namespace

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

bool CDRMDisplayWatch::Offer(const DRMOutput& output)
{
  const std::string name = QualifiedOutputName(output);
  const std::string plain = output.name;

  if (m_inUse.name.empty())
  {
    CLog::LogF(LOGINFO,
               "a display was connected to {} and Kodi shows itself on no output: Kodi is "
               "started again once nothing plays",
               name);
    int answer = ANSWER_LATER;
    while (!m_bStop)
    {
      answer = CallApp([name] { return RestartUnasked(name); }, 30s);
      if (answer != ANSWER_LATER)
        break;
      CThread::Sleep(AFTER_VIDEO_TIME);
    }
    if (answer == ANSWER_MOVED_UNASKED)
    {
      CLog::LogF(LOGINFO, "Kodi is started again to show itself on {}", name);
      return true;
    }
    if (answer == ANSWER_SPENT)
      CLog::LogF(LOGINFO,
                 "Kodi was started again unasked {} times since the system started, or once for "
                 "{}: not again",
                 UNASKED_MOVES, name);
    return false;
  }

  CLog::LogF(LOGINFO,
             "a display was connected to {}, which Kodi would use rather than {}: the user is "
             "asked",
             name, m_inUse.name);

  int answer = ANSWER_NOT_SHOWN;
  for (int i = 0; i < ASK_TRIES && !m_bStop; ++i)
  {
    if (i > 0)
      CThread::Sleep(ASK_AGAIN_TIME);
    if (m_bStop)
      break;
    answer = CallApp([plain, name] { return PutQuestion(plain, name); }, 30s);
    if (answer != ANSWER_NOT_SHOWN && answer != ANSWER_LATER && answer != -1)
      break;
  }
  if (m_bStop)
    return false;

  switch (answer)
  {
    case ANSWER_MOVED:
      CLog::LogF(LOGINFO, "the user said to move: Kodi is started again to show itself on {}",
                 name);
      return true;
    case ANSWER_MOVED_UNASKED:
      CLog::LogF(LOGINFO,
                 "nobody answered and nothing plays: Kodi is started again to show itself on {}",
                 name);
      return true;
    case ANSWER_STAY:
      CLog::LogF(LOGINFO,
                 "Kodi stays on {}: {} is not offered again unless it is unplugged and plugged "
                 "in again",
                 m_inUse.name, name);
      m_declined.emplace_back(name);
      return false;
    case ANSWER_SPENT:
      CLog::LogF(LOGINFO,
                 "nobody answered; Kodi was started again unasked {} times since the system "
                 "started, or once for {}: it stays on {}",
                 UNASKED_MOVES, name, m_inUse.name);
      return false;
    default:
      CLog::LogF(LOGINFO,
                 "the question could not be put, or nobody could be moved (a video, a dialog, "
                 "something playing): Kodi stays on {}",
                 m_inUse.name);
      return false;
  }
}

void CDRMDisplayWatch::Process()
{
  try
  {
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

  // What a later look is compared with: the outputs as the start saw them. Where the start
  // did not look at every device, a first look is taken here, when one may be.
  bool known = !m_seen.Empty();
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
  unsigned int looks = 0;
  bool pending = false;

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
        }
        udev_device_unref(device);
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

    if ((known && !pending) || now < notBefore)
      continue;

    // Nothing is looked at, and nothing is asked of Kodi, where no display could be a reason
    // to move. (What the settings name is told to this: SetAsked().)
    const std::string asked = Asked();
    if (!CanDoBetter(m_inUse, asked))
    {
      pending = false;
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

    DRMLook found = CDRMUtils::LookAtOutputs();
    if (found.Empty())
    {
      // (asked again later: what was pending stays so)
      notBefore = std::chrono::steady_clock::now() + AFTER_VIDEO_TIME;
      continue;
    }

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
    m_seen = std::move(found);

    if (!better.name.empty() && !m_bStop && Offer(better))
      break;
  }

  udev_monitor_unref(monitor);
  udev_unref(udev);
}
