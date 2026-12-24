/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDMessageQueue.h"

#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "utils/log.h"

#include <cstdint>
#include <math.h>
#include <mutex>

using namespace std::chrono_literals;

CDVDMessageQueue::CDVDMessageQueue(const std::string &owner) : m_hEvent(true), m_owner(owner)
{
  m_iDataSize     = 0;
  m_bInitialized = false;

  m_TimeBack = DVD_NOPTS_VALUE;
  m_TimeFront = DVD_NOPTS_VALUE;
  m_TimeSize = 1.0 / 4.0; /* 4 seconds */
  m_iMaxDataSize = 0;
}

CDVDMessageQueue::~CDVDMessageQueue()
{
  // remove all remaining messages
  Flush(CDVDMsg::NONE);
}

void CDVDMessageQueue::Init()
{
  m_iDataSize = 0;
  m_bAbortRequest = false;
  m_bInitialized = true;
  m_TimeBack = DVD_NOPTS_VALUE;
  m_TimeFront = DVD_NOPTS_VALUE;
  m_drain.reset();
}

void CDVDMessageQueue::Flush(CDVDMsg::Message type)
{
  std::unique_lock lock(m_section);

  m_messages.remove_if([type](const DVDMessageListItem &item){
    return type == CDVDMsg::NONE || item.message->IsType(type);
  });

  m_prioMessages.remove_if([type](const DVDMessageListItem &item){
    return type == CDVDMsg::NONE || item.message->IsType(type);
  });

  if (type == CDVDMsg::DEMUXER_PACKET ||  type == CDVDMsg::NONE)
  {
    m_iDataSize = 0;
    m_TimeBack = DVD_NOPTS_VALUE;
    m_TimeFront = DVD_NOPTS_VALUE;
  }
}

void CDVDMessageQueue::Abort()
{
  std::unique_lock lock(m_section);

  m_bAbortRequest = true;
  // Wake the closing thread immediately, even if it has not begun waiting.
  if (m_drain)
    m_drain->Wait(0ms, SYNCSOURCE_ANY);

  // inform waiter for abort action
  m_hEvent.Set();
}

void CDVDMessageQueue::End()
{
  std::unique_lock lock(m_section);

  Flush(CDVDMsg::NONE);

  m_bInitialized = false;
  m_iDataSize = 0;
  m_bAbortRequest = false;
}

MsgQueueReturnCode CDVDMessageQueue::Put(const std::shared_ptr<CDVDMsg>& pMsg, int priority)
{
  return Put(pMsg, priority, true);
}

MsgQueueReturnCode CDVDMessageQueue::PutBack(const std::shared_ptr<CDVDMsg>& pMsg, int priority)
{
  return Put(pMsg, priority, false);
}

MsgQueueReturnCode CDVDMessageQueue::Put(const std::shared_ptr<CDVDMsg>& pMsg,
                                         int priority,
                                         bool front)
{
  std::unique_lock lock(m_section);

  if (!m_bInitialized)
  {
    CLog::Log(LOGWARNING, "CDVDMessageQueue({})::Put MSGQ_NOT_INITIALIZED", m_owner);
    return MSGQ_NOT_INITIALIZED;
  }
  if (!pMsg)
  {
    CLog::Log(LOGFATAL, "CDVDMessageQueue({})::Put MSGQ_INVALID_MSG", m_owner);
    return MSGQ_INVALID_MSG;
  }

  if (priority > 0)
  {
    int prio = priority;
    if (!front)
      prio++;

    auto it = std::find_if(m_prioMessages.begin(), m_prioMessages.end(),
                           [prio](const DVDMessageListItem &item){
                             return prio <= item.priority;
                           });
    m_prioMessages.emplace(it, pMsg, priority);
  }
  else
  {
    if (m_messages.empty())
    {
      m_iDataSize = 0;
      m_TimeBack = DVD_NOPTS_VALUE;
      m_TimeFront = DVD_NOPTS_VALUE;
    }

    if (front)
      m_messages.emplace_front(pMsg, priority);
    else
      m_messages.emplace_back(pMsg, priority);
  }

  if (pMsg->IsType(CDVDMsg::DEMUXER_PACKET) && priority == 0)
  {
    DemuxPacket* packet = static_cast<CDVDMsgDemuxerPacket*>(pMsg.get())->GetPacket();
    if (packet)
    {
      m_iDataSize += packet->iSize;
      if (front)
        UpdateTimeFront();
      else
        UpdateTimeBack();
    }
  }

  // inform waiter for new packet
  m_hEvent.Set();

  return MSGQ_OK;
}

MsgQueueReturnCode CDVDMessageQueue::Get(std::shared_ptr<CDVDMsg>& pMsg,
                                         std::chrono::milliseconds timeout,
                                         int& priority,
                                         std::shared_ptr<CDVDMsgDemuxerPacket>* following,
                                         bool cannotDrain)
{
  if (following)
    following->reset();
  std::unique_lock lock(m_section);

  int ret = 0;

  if (!m_bInitialized)
  {
    CLog::Log(LOGFATAL, "CDVDMessageQueue({})::Get MSGQ_NOT_INITIALIZED", m_owner);
    return MSGQ_NOT_INITIALIZED;
  }

  while (!m_bAbortRequest)
  {
    if (m_drain && cannotDrain && m_prioMessages.empty())
    {
      // The consumer cannot play queued data and no pending control can
      // resume it. Leave the data alone and wake the closing thread.
      Abort();
      return MSGQ_ABORT;
    }
    std::list<DVDMessageListItem> &msgs = (priority > 0 || !m_prioMessages.empty()) ? m_prioMessages : m_messages;

    if (!msgs.empty() && (msgs.back().priority >= priority || m_drain))
    {
      DVDMessageListItem& item(msgs.back());
      priority = item.priority;

      if (item.message->IsType(CDVDMsg::DEMUXER_PACKET) && item.priority == 0)
      {
        // The queue owns this message throughout the read.
        DemuxPacket* packet = static_cast<CDVDMsgDemuxerPacket*>(item.message.get())->GetPacket();
        if (packet)
        {
          m_iDataSize -= packet->iSize;
        }
      }

      pMsg = std::move(item.message);
      msgs.pop_back();
      // Take a reference under the existing lock. Do not consume the next packet,
      // wait for it, or look past a control message or a discarded packet.
      if (following && priority == 0 && !msgs.empty() &&
          pMsg->IsType(CDVDMsg::DEMUXER_PACKET) &&
          msgs.back().message->IsType(CDVDMsg::DEMUXER_PACKET))
      {
        auto* current = static_cast<CDVDMsgDemuxerPacket*>(pMsg.get());
        auto* next = static_cast<CDVDMsgDemuxerPacket*>(msgs.back().message.get());
        const auto* a = current->GetPacket();
        const auto* b = next->GetPacket();
        if (a && b && !current->GetPacketDrop() && !next->GetPacketDrop() &&
            !a->m_inputDropped && !b->m_inputDropped &&
            a->iStreamId == b->iStreamId && a->demuxerId == b->demuxerId &&
            a->iGroupId == b->iGroupId)
          *following = std::static_pointer_cast<CDVDMsgDemuxerPacket>(msgs.back().message);
      }
      UpdateTimeBack();
      ret = MSGQ_OK;
      break;
    }
    else if (timeout == 0ms)
    {
      ret = MSGQ_TIMEOUT;
      break;
    }
    else
    {
      m_hEvent.Reset();
      lock.unlock();

      // wait for a new message
      if (!m_hEvent.Wait(timeout))
        return MSGQ_TIMEOUT;

      lock.lock();
    }
  }

  if (m_bAbortRequest)
    return MSGQ_ABORT;

  return (MsgQueueReturnCode)ret;
}

CEvent& CDVDMessageQueue::PrepareMessageWait()
{
  std::unique_lock lock(m_section);
  // Put() sets the event with each message and Abort() with the abort, but Get() clears it only
  // when it waits: after a message that was taken at once (a timeout of 0) it is still set
  if (m_bInitialized && !m_bAbortRequest && m_messages.empty() && m_prioMessages.empty())
    m_hEvent.Reset();
  else
    m_hEvent.Set();
  return m_hEvent;
}

void CDVDMessageQueue::UpdateTimeFront()
{
  if (!m_messages.empty())
  {
    auto &item = m_messages.front();
    if (item.message->IsType(CDVDMsg::DEMUXER_PACKET))
    {
      DemuxPacket* packet =
          std::static_pointer_cast<CDVDMsgDemuxerPacket>(item.message)->GetPacket();
      if (packet)
      {
        if (packet->dts != DVD_NOPTS_VALUE)
          m_TimeFront = packet->dts;
        else if (packet->pts != DVD_NOPTS_VALUE)
          m_TimeFront = packet->pts;

        if (m_TimeBack == DVD_NOPTS_VALUE)
          m_TimeBack = m_TimeFront;
      }
    }
  }
}

void CDVDMessageQueue::UpdateTimeBack()
{
  if (!m_messages.empty())
  {
    auto &item = m_messages.back();
    if (item.message->IsType(CDVDMsg::DEMUXER_PACKET))
    {
      DemuxPacket* packet =
          std::static_pointer_cast<CDVDMsgDemuxerPacket>(item.message)->GetPacket();
      if (packet)
      {
        if (packet->dts != DVD_NOPTS_VALUE)
          m_TimeBack = packet->dts;
        else if (packet->pts != DVD_NOPTS_VALUE)
          m_TimeBack = packet->pts;

        if (m_TimeFront == DVD_NOPTS_VALUE)
          m_TimeFront = m_TimeBack;
      }
    }
  }
}

unsigned CDVDMessageQueue::GetPacketCount(CDVDMsg::Message type)
{
  std::unique_lock lock(m_section);

  if (!m_bInitialized)
    return 0;

  unsigned count = 0;
  for (const auto &item : m_messages)
  {
    if(item.message->IsType(type))
      count++;
  }
  for (const auto &item : m_prioMessages)
  {
    if(item.message->IsType(type))
      count++;
  }

  return count;
}

bool CDVDMessageQueue::HasPendingSeek() const
{
  std::unique_lock lock(m_section);
  const auto movesPlayback = [](const DVDMessageListItem& item)
  {
    return item.message->IsType(CDVDMsg::PLAYER_SEEK) ||
           item.message->IsType(CDVDMsg::PLAYER_SEEK_CHAPTER) ||
           item.message->IsType(CDVDMsg::PLAYER_SET_STATE);
  };
  return std::any_of(m_messages.begin(), m_messages.end(), movesPlayback) ||
         std::any_of(m_prioMessages.begin(), m_prioMessages.end(), movesPlayback);
}

void CDVDMessageQueue::PutSubtitleRefresh(const std::shared_ptr<CDVDMsgPlayerSeek>& seek)
{
  // Hold the queue through the insertion. A later seek supersedes
  // this one in VideoPlayer, just as it does for two manual seeks.
  std::unique_lock lock(m_section);
  if (m_bInitialized && !m_bAbortRequest && !HasPendingSeek())
    Put(seek);
}

bool CDVDMessageQueue::IsEmpty() const
{
  std::unique_lock lock(m_section);

  return m_messages.empty() && m_prioMessages.empty();
}

void CDVDMessageQueue::WaitUntilEmpty()
{
  CLog::Log(LOGINFO, "CDVDMessageQueue({})::WaitUntilEmpty", m_owner);
  auto msg = std::make_shared<CDVDMsgGeneralSynchronize>(40s, SYNCSOURCE_ANY);
  {
    std::unique_lock lock(m_section);
    if (m_bAbortRequest || Put(msg) != MSGQ_OK)
      return;
    m_drain = msg;
  }

  msg->Wait(m_bAbortRequest, 0);

  {
    std::unique_lock lock(m_section);
    m_drain.reset();
  }
}

int CDVDMessageQueue::GetLevel(bool dataLevel) const
{
  std::unique_lock lock(m_section);

  if (m_iDataSize > m_iMaxDataSize)
    return 100;
  if (m_iDataSize == 0)
    return 0;

  if (IsDataBased() || dataLevel)
  {
    return std::min(100,
                    static_cast<int>(static_cast<int64_t>(100) * m_iDataSize / m_iMaxDataSize));
  }

  int level = std::min(100.0, ceil(100.0 * m_TimeSize * (m_TimeFront - m_TimeBack) / DVD_TIME_BASE ));

  // if we added lots of packets with NOPTS, make sure that the queue is not signalled empty
  if (level == 0 && m_iDataSize != 0)
  {
    CLog::Log(LOGDEBUG, "CDVDMessageQueue::GetLevel() - can't determine level");
    return 1;
  }

  return level;
}

double CDVDMessageQueue::GetTimeSize() const
{
  std::unique_lock lock(m_section);

  if (IsDataBased())
    return 0.0;
  else
    return (m_TimeFront - m_TimeBack) / DVD_TIME_BASE;
}

bool CDVDMessageQueue::IsDataBased() const
{
  std::unique_lock lock(m_section);

  return (m_TimeBack == DVD_NOPTS_VALUE  ||
          m_TimeFront == DVD_NOPTS_VALUE ||
          m_TimeFront <= m_TimeBack);
}
