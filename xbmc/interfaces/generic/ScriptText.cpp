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

CScriptText::CScriptText(std::optional<std::string> text, std::chrono::seconds limit)
  : m_text(std::move(text)), m_end(Clock::now() + limit)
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
  std::erase_if(running, [&addonId](const auto& item)
                { return item->m_addonId == addonId || item->Expired(); });
  if (text && !text->m_asked && !text->Expired())
  {
    text->m_addonId = addonId;
    text->m_scriptId.reset();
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
  if (offered.second.get() == this)
    offered = {};
  Drop(this);
}

CScriptText::Reply CScriptText::Answer(std::string_view addonId,
                                       long scriptId,
                                       bool hidden,
                                       std::string& text)
{
  std::unique_lock guard(lock);
  const auto find = [addonId]() -> std::shared_ptr<CScriptText>
  {
    const auto it = std::ranges::find(running, addonId, &CScriptText::m_addonId);
    return it == running.end() ? nullptr : *it;
  };
  started.wait_for(guard, START_LIMIT,
                   [&find]
                   {
                     const auto item = find();
                     return !item || item->m_scriptId.has_value();
                   });

  const auto item = find();
  if (!item || !item->m_scriptId || *item->m_scriptId != scriptId)
    return Reply::KEYBOARD;

  // The first request ends it, whatever comes of it.
  Drop(item.get());
  if (hidden || item->Expired())
    return Reply::KEYBOARD;
  item->m_asked = true;
  if (!item->m_text)
    return Reply::DECLINED;
  text = *item->m_text;
  return Reply::TEXT;
}
