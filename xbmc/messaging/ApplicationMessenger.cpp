/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ApplicationMessenger.h"

#include "ServiceBroker.h"
#include "guilib/GUIMessage.h"
#include "messaging/IMessageTarget.h"
#include "threads/Event.h"
#include "threads/SingleLock.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

namespace KODI
{
namespace MESSAGING
{

namespace
{
// the stop of the CStopScope of this thread, if any
thread_local CEvent* t_stop = nullptr;
} // unnamed namespace

class CDelayedMessage : public CThread
{
  public:
    CDelayedMessage(const ThreadMessage& msg, unsigned int delay);
    void Process() override;

  private:
    unsigned int   m_delay;
    ThreadMessage  m_msg;
};

CDelayedMessage::CDelayedMessage(const ThreadMessage& msg, unsigned int delay)
  : CThread("DelayedMessage"), m_msg(msg)
{
  m_delay = delay;
}

void CDelayedMessage::Process()
{
  CThread::Sleep(std::chrono::milliseconds(m_delay));

  if (!m_bStop)
    CServiceBroker::GetAppMessenger()->PostMsg(m_msg.dwMessage, m_msg.param1, m_msg.param1,
                                               m_msg.lpVoid, m_msg.strParam, m_msg.params);
}

CApplicationMessenger::CApplicationMessenger() = default;

CApplicationMessenger::~CApplicationMessenger()
{
  Cleanup();
}

void CApplicationMessenger::Stop()
{
  {
    std::unique_lock lock(m_critSection);

    // with the lock, so that no message is queued after Cleanup()
    m_bStop = true;

    for (const auto& waitEvent : m_openDialogs)
      waitEvent->Set();
  }

  Cleanup();
}

void CApplicationMessenger::Cleanup()
{
  // taken out with the lock, discarded without it: freeing a payload may need a lock that a
  // thread holds while it waits to queue a message
  std::queue<ThreadMessage*> messages;
  std::queue<ThreadMessage*> windowMessages;
  {
    std::unique_lock lock(m_critSection);
    std::swap(messages, m_vecMessages);
    std::swap(windowMessages, m_vecWindowMessages);
  }

  for (auto* queue : {&messages, &windowMessages})
  {
    while (!queue->empty())
    {
      ThreadMessage* pMsg = queue->front();
      queue->pop();

      Discard(*pMsg);
      if (pMsg->waitEvent)
        pMsg->waitEvent->Set();

      delete pMsg;
    }
  }
}

void CApplicationMessenger::Discard(ThreadMessage& msg)
{
  if (msg.dwMessage == TMSG_CALLBACK)
  {
    if (msg.callbackDiscard)
      msg.callbackDiscard(msg.callbackData);
    return;
  }

  PayloadDiscard discard = nullptr;
  {
    std::unique_lock lock(m_critSection);
    const auto it = m_discards.find(msg.dwMessage & TMSG_MASK_MESSAGE);
    if (it != m_discards.end())
      discard = it->second;
  }
  if (discard)
    discard(msg);
}

int CApplicationMessenger::SendMsg(ThreadMessage&& message, bool wait)
{
  std::shared_ptr<CEvent> waitEvent;
  std::shared_ptr<std::atomic<int>> result;
  std::shared_ptr<std::atomic<bool>> claimed;

  if (wait)
  {
    //Initialize result here as it's not needed for posted messages
    message.result = std::make_shared<std::atomic<int>>(-1);
    // check that we're not being called from our application thread, else we'll be waiting
    // forever!
    if (m_guiThreadId != CThread::GetCurrentThreadId())
    {
      message.waitEvent = std::make_shared<CEvent>(true);
      waitEvent = message.waitEvent;
      result = message.result;
      // a thread of a server that stops gives it up (CStopScope)
      if (t_stop)
      {
        message.claimed = std::make_shared<std::atomic<bool>>(false);
        claimed = message.claimed;
      }
    }
    else
    {
      //OutputDebugString("Attempting to wait on a SendMessage() from our application thread will cause lockup!\n");
      //OutputDebugString("Sending immediately\n");
      ProcessMessage(&message);
      return *message.result;
    }
  }

  TakeCallbackDiscard(message);

  if (m_bStop)
  {
    Discard(message);
    return -1;
  }

  ThreadMessage* msg = new ThreadMessage(std::move(message));

  // once queued the app thread may process and delete msg, so touching it after
  // this is a race (yarc - "yet another race condition")
  if (!Enqueue(msg))
    return -1;

  if (waitEvent) // ... it just so happens we have a spare reference to the
                 //  waitEvent ... just for such contingencies :)
  {
    // ensure the thread doesn't hold the graphics lock
    CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
    //! @todo This won't really help as winSystem can die every single
    // moment on shutdown. A shared ptr would be a more valid solution
    // depending on the design dependencies.
    if (winSystem)
    {
      CSingleExit exit(winSystem->GetGfxContext());
      if (claimed && !WaitUnlessStopped(waitEvent, *claimed, *t_stop))
        return -1;
      waitEvent->Wait();
    }
    return *result;
  }

  return -1;
}

bool CApplicationMessenger::WaitUnlessStopped(const std::shared_ptr<CEvent>& waitEvent,
                                              std::atomic<bool>& claimed,
                                              CEvent& stop)
{
  {
    XbmcThreads::CEventGroup group{waitEvent.get(), &stop};
    if (group.wait() != &stop)
      return true;
  }

  // not taken yet: dropped, it is never processed
  if (!claimed.exchange(true))
    return false;

  // being processed: waited for, unless it is a question or a notice on screen (see Stop())
  std::unique_lock lock(m_critSection);
  return std::ranges::find(m_openDialogs, waitEvent) == m_openDialogs.end();
}

CApplicationMessenger::CStopScope::CStopScope(CEvent& stop) : m_previous(t_stop)
{
  t_stop = &stop;
}

CApplicationMessenger::CStopScope::~CStopScope()
{
  t_stop = m_previous;
}

CEvent* CApplicationMessenger::CStopScope::Current()
{
  return t_stop;
}

bool CApplicationMessenger::Enqueue(ThreadMessage* msg)
{
  {
    std::unique_lock lock(m_critSection);
    if (!m_bStop)
    {
      if (msg->dwMessage == TMSG_GUI_MESSAGE)
        m_vecWindowMessages.push(msg);
      else
        m_vecMessages.push(msg);

      return true;
    }
  }

  Discard(*msg);
  delete msg;
  return false;
}

void CApplicationMessenger::TakeCallbackDiscard(ThreadMessage& msg)
{
  // read now: a callback that does not own what it points to may be gone when it is discarded
  if (msg.dwMessage == TMSG_CALLBACK && msg.lpVoid)
  {
    const auto* callback = static_cast<const ThreadMessageCallback*>(msg.lpVoid);
    msg.callbackDiscard = callback->discard;
    msg.callbackData = callback->userptr;
  }
}

int CApplicationMessenger::SendMsg(uint32_t messageId)
{
   return SendMsg(ThreadMessage{ messageId }, true);
}

int CApplicationMessenger::SendMsg(uint32_t messageId, int param1, int param2, void* payload)
{
  return SendMsg(ThreadMessage{ messageId, param1, param2, payload }, true);
}

bool CApplicationMessenger::SendMsgAbortable(
    uint32_t messageId, int param1, int param2, void* payload, CEvent& abortEvent)
{
  if (m_guiThreadId == CThread::GetCurrentThreadId())
  {
    SendMsg(messageId, param1, param2, payload);
    return true;
  }

  ThreadMessage message{messageId, param1, param2, payload};
  TakeCallbackDiscard(message);

  if (m_bStop || abortEvent.Signaled())
  {
    Discard(message);
    return false;
  }

  auto waitEvent = std::make_shared<CEvent>(true);
  auto claimed = std::make_shared<std::atomic<bool>>(false);
  ThreadMessage* msg = new ThreadMessage(std::move(message));
  msg->waitEvent = waitEvent;
  msg->claimed = claimed;
  if (!Enqueue(msg)) // msg may be deleted from here on
    return false;

  // ensure the thread doesn't hold the graphics lock
  std::optional<CSingleExit> exit;
  if (CWinSystemBase* winSystem = CServiceBroker::GetWinSystem(); winSystem)
    exit.emplace(winSystem->GetGfxContext());

  {
    // the stop of a CStopScope ends the wait as abortEvent does
    XbmcThreads::CEventGroup group =
        t_stop ? XbmcThreads::CEventGroup{waitEvent.get(), &abortEvent, t_stop}
               : XbmcThreads::CEventGroup{waitEvent.get(), &abortEvent};
    // drop it, unless the app thread has already taken it
    if (group.wait() != waitEvent.get() && !claimed->exchange(true))
      return false;
  }
  waitEvent->Wait();
  // not claimed if Cleanup() released it at shutdown
  return claimed->load();
}

int CApplicationMessenger::SendMsgAbortable(uint32_t messageId,
                                            int param1,
                                            int param2,
                                            std::shared_ptr<void> payload,
                                            CEvent& abortEvent,
                                            std::string strParam)
{
  if (m_guiThreadId == CThread::GetCurrentThreadId())
    return SendMsg(messageId, param1, param2, payload.get(), std::move(strParam));

  if (m_bStop || abortEvent.Signaled() || (t_stop && t_stop->Signaled()))
    return -1;

  auto waitEvent = std::make_shared<CEvent>(true);
  auto result = std::make_shared<std::atomic<int>>(-1);
  auto claimed = std::make_shared<std::atomic<bool>>(false);
  // The cancellation belongs to the message. The window can be reused or
  // already open for a different thread when this request is dispatched.
  const auto abandoned =
      messageId == TMSG_GUI_DIALOG_OPEN || messageId == TMSG_GUI_DIALOG_SELECT
          ? std::make_shared<std::atomic<bool>>(false)
          : nullptr;
  ThreadMessage* msg =
      new ThreadMessage{messageId, param1, param2, payload.get(), std::move(strParam), {}};
  msg->dialogAbandoned = abandoned;
  msg->payloadOwner = std::move(payload);
  msg->waitEvent = waitEvent;
  msg->result = result;
  msg->claimed = claimed;
  if (!Enqueue(msg)) // msg may be deleted from here on
    return -1;

  // ensure the thread doesn't hold the graphics lock
  std::optional<CSingleExit> exit;
  if (CWinSystemBase* winSystem = CServiceBroker::GetWinSystem(); winSystem)
    exit.emplace(winSystem->GetGfxContext());

  XbmcThreads::CEventGroup group =
      t_stop ? XbmcThreads::CEventGroup{waitEvent.get(), &abortEvent, t_stop}
             : XbmcThreads::CEventGroup{waitEvent.get(), &abortEvent};
  if (group.wait() != waitEvent.get())
  {
    // Drop a queued message. If dispatch started, the render loop can
    // observe the cancellation even if the window has yet to initialize.
    if (claimed->exchange(true) && abandoned)
      abandoned->store(true);
    return -1;
  }
  return *result;
}

int CApplicationMessenger::SendMsg(uint32_t messageId, int param1, int param2, void* payload, std::string strParam)
{
  return SendMsg(ThreadMessage{messageId, param1, param2, payload, std::move(strParam),
                               std::vector<std::string>{}},
                 true);
}

int CApplicationMessenger::SendMsg(uint32_t messageId, int param1, int param2, void* payload, std::string strParam, std::vector<std::string> params)
{
  return SendMsg(
      ThreadMessage{messageId, param1, param2, payload, std::move(strParam), std::move(params)},
      true);
}

void CApplicationMessenger::PostMsg(uint32_t messageId)
{
  SendMsg(ThreadMessage{ messageId }, false);
}

void CApplicationMessenger::PostMsg(uint32_t messageId, int64_t param3)
{
  SendMsg(ThreadMessage{ messageId, param3 }, false);
}

void CApplicationMessenger::PostMsg(uint32_t messageId, int param1, int param2, void* payload)
{
  SendMsg(ThreadMessage{ messageId, param1, param2, payload }, false);
}

void CApplicationMessenger::PostMsg(uint32_t messageId, int param1, int param2, void* payload, std::string strParam)
{
  SendMsg(ThreadMessage{messageId, param1, param2, payload, std::move(strParam),
                        std::vector<std::string>{}},
          false);
}

void CApplicationMessenger::PostMsg(uint32_t messageId, int param1, int param2, void* payload, std::string strParam, std::vector<std::string> params)
{
  SendMsg(ThreadMessage{messageId, param1, param2, payload, std::move(strParam), std::move(params)},
          false);
}

void CApplicationMessenger::ProcessMessages()
{
  // process threadmessages
  std::unique_lock lock(m_critSection);
  while (!m_vecMessages.empty())
  {
    ThreadMessage* pMsg = m_vecMessages.front();
    //first remove the message from the queue, else the message could be processed more then once
    m_vecMessages.pop();

    //Leave here as the message might make another
    //thread call processmessages or sendmessage

    std::shared_ptr<CEvent> waitEvent = pMsg->waitEvent;
    lock.unlock(); // <- see the large comment in SendMessage ^

    ProcessMessage(pMsg);

    if (waitEvent)
      waitEvent->Set();
    delete pMsg;

    lock.lock();
  }
}

void CApplicationMessenger::ProcessMessage(ThreadMessage *pMsg)
{
  // the sender gave up waiting and dropped it
  if (pMsg->claimed && pMsg->claimed->exchange(true))
  {
    Discard(*pMsg);
    return;
  }

  //special case for this that we handle ourselves
  if (pMsg->dwMessage == TMSG_CALLBACK)
  {
    ThreadMessageCallback *callback = static_cast<ThreadMessageCallback*>(pMsg->lpVoid);
    callback->callback(callback->userptr);
    return;
  }

  std::unique_lock lock(m_critSection);
  int mask = pMsg->dwMessage & TMSG_MASK_MESSAGE;

  const auto it = m_mapTargets.find(mask);
  if (it != m_mapTargets.end())
  {
    // Stop() may be called before this returns, and must let go whoever waits for it
    const std::shared_ptr<CEvent> dialogEvent{pMsg->dwMessage == TMSG_GUI_DIALOG_YESNO ||
                                                      pMsg->dwMessage == TMSG_GUI_DIALOG_OK ||
                                                      pMsg->dwMessage == TMSG_GUI_DIALOG_SELECT
                                                  ? pMsg->waitEvent
                                                  : nullptr};
    if (dialogEvent)
      m_openDialogs.emplace_back(dialogEvent);

    {
      CSingleExit exit(m_critSection);
      it->second->OnApplicationMessage(pMsg);
    }

    if (dialogEvent)
      std::erase(m_openDialogs, dialogEvent);
  }
  else
    CLog::LogF(LOGERROR, "receiver {} is not defined", mask);
}

void CApplicationMessenger::ProcessWindowMessages()
{
  std::unique_lock lock(m_critSection);
  //message type is window, process window messages
  while (!m_vecWindowMessages.empty())
  {
    ThreadMessage* pMsg = m_vecWindowMessages.front();
    //first remove the message from the queue, else the message could be processed more then once
    m_vecWindowMessages.pop();

    // leave here in case we make more thread messages from this one

    std::shared_ptr<CEvent> waitEvent = pMsg->waitEvent;
    lock.unlock(); // <- see the large comment in SendMessage ^

    ProcessMessage(pMsg);
    if (waitEvent)
      waitEvent->Set();
    delete pMsg;

    lock.lock();
  }
}

void CApplicationMessenger::SendGUIMessage(const CGUIMessage &message, int windowID, bool waitResult)
{
  ThreadMessage tMsg(TMSG_GUI_MESSAGE);
  tMsg.param1 = windowID == WINDOW_INVALID ? 0 : windowID;
  tMsg.lpVoid = new CGUIMessage(message);
  SendMsg(std::move(tMsg), waitResult);
}

void CApplicationMessenger::RegisterReceiver(IMessageTarget* target, PayloadDiscard discard)
{
  std::unique_lock lock(m_critSection);
  const int mask = target->GetMessageMask();
  m_mapTargets.insert(std::make_pair(mask, target));
  if (discard)
    m_discards.insert(std::make_pair(mask, discard));
}

bool CApplicationMessenger::IsProcessThread() const
{
  return m_processThreadId == CThread::GetCurrentThreadId();
}
}
}
