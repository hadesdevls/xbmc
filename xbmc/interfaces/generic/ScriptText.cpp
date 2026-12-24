/*
 *  Copyright (C) 2026 Hades
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "ScriptText.h"

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <utility>
#include <vector>

using namespace std::chrono_literals;

namespace
{
// A script can ask before the thread that started it knows its id.
constexpr auto START_LIMIT = 2s;

std::mutex lock;
std::condition_variable started;
std::pair<std::string, std::shared_ptr<CScriptText>> offered;
std::vector<std::shared_ptr<CScriptText>> running;
} // namespace

std::atomic_int CScriptText::m_waiting{0};

CScriptText::CScriptText(std::optional<std::string> text, std::chrono::seconds limit, Run run)
  : m_text(std::move(text)), m_end(Clock::now() + limit), m_background(run == Run::BACKGROUND)
{
}

void CScriptText::Offer(const std::string& url, const std::shared_ptr<CScriptText>& text)
{
  std::lock_guard guard(lock);
  offered = {url, text};
}

std::shared_ptr<CScriptText> CScriptText::Take(const std::string& url)
{
  std::lock_guard guard(lock);
  if (!offered.second)
    return {};
  if (offered.second->Expired())
    offered = {};
  if (offered.first != url)
    return {};
  return std::exchange(offered, {}).second;
}

void CScriptText::Drop(const CScriptText* text)
{
  std::erase_if(running, [text](const auto& item) { return item.get() == text; });
  m_waiting = static_cast<int>(running.size());
  started.notify_all();
}

void CScriptText::Starting(const std::string& addonId, const std::shared_ptr<CScriptText>& text)
{
  std::lock_guard guard(lock);
  std::erase_if(running,
                [&addonId](const auto& item)
                {
                  const bool same = item->m_addonId == addonId;
                  if (!item->m_background || item->m_over)
                    return same || item->Expired();
                  item->m_followed |= same;
                  return false;
                });
  if (text && (text->m_background || (!text->m_used && !text->Expired())))
  {
    text->m_addonId = addonId;
    text->m_scriptId.reset();
    text->m_over = text->m_followed = false;
    running.push_back(text);
  }
  m_waiting = static_cast<int>(running.size());
  started.notify_all();
}

void CScriptText::Started(int scriptId)
{
  std::lock_guard guard(lock);
  if (scriptId < 0)
    Drop(this);
  m_scriptId = scriptId;
  started.notify_all();
}

void CScriptText::End()
{
  std::lock_guard guard(lock);
  if (std::ranges::none_of(running, [this](const auto& item) { return item.get() == this; }))
    return;
  m_neverAsked = !m_used;
  // The script can go on after its folder is done, and ask then. Its id stays its own until the
  // add-on runs again.
  if (m_background && !m_followed)
    m_over = true;
  else
    Drop(this);
}

void CScriptText::Leave()
{
  std::lock_guard guard(lock);
  if (offered.second.get() == this)
    offered = {};
  m_background = m_used = true;
}

std::shared_ptr<CScriptText> CScriptText::Find(std::unique_lock<std::mutex>& guard,
                                               std::string_view addonId,
                                               long scriptId)
{
  std::shared_ptr<CScriptText> item;
  started.wait_for(guard, START_LIMIT,
                   [&]
                   {
                     bool starting = false;
                     for (const auto& other : running)
                     {
                       if (other->m_addonId != addonId)
                         continue;
                       if (other->m_scriptId == scriptId)
                         item = other;
                       starting |= !other->m_scriptId;
                     }
                     return item || !starting;
                   });
  return item;
}

bool CScriptText::IsQuiet(std::string_view addonId, long scriptId, bool asks)
{
  std::unique_lock guard(lock);
  const auto item = Find(guard, addonId, scriptId);
  if (!item || !item->m_background)
    return false;
  if (asks)
    item->m_called = true;
  return true;
}

CScriptText::Reply CScriptText::Answer(std::string_view addonId,
                                       long scriptId,
                                       bool hidden,
                                       std::string& text)
{
  std::unique_lock guard(lock);
  const auto item = Find(guard, addonId, scriptId);
  if (!item)
    return Reply::KEYBOARD;

  // The words are for the first request, whatever comes of it.
  const bool first = !std::exchange(item->m_used, true) && !item->Expired();
  if (!item->m_background)
  {
    if (hidden || !first)
    {
      Drop(item.get());
      return Reply::KEYBOARD;
    }
    // The user is there for whatever else a run with words asks for. One that was only made to
    // find out has nothing else to ask the user.
    if (item->m_text)
      Drop(item.get());
    else
      item->m_background = true;
  }
  if (hidden)
    return Reply::DECLINED;
  item->m_asked = true;
  if (!first || !item->m_text)
    return Reply::DECLINED;
  text = *item->m_text;
  return Reply::TEXT;
}
